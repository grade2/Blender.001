/* SPDX-FileCopyrightText: 2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 */

#include <bit>
#include <cstdio>

#include "DNA_userdef_types.h"

#include "BKE_image.hh"
#include "BKE_image_gpu.hh"
#include "BKE_paint.hh"
#include "BKE_paint_bvh.hh"

#include "BLI_math_base_c.hh"
#include "BLI_task.hh"

#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_texture.hh"

#include "draw_common.hh"
#include "draw_context_private.hh"
#include "draw_debug.hh"
#include "draw_defines.hh"
#include "draw_manager.hh"
#include "draw_pass.hh"
#include "draw_shader.hh"

namespace blender::draw {

std::atomic<uint32_t> Manager::global_sync_counter_ = 1;

Manager::~Manager()
{
  if (compute_disabled_visibility_shader_) {
    GPU_shader_free(compute_disabled_visibility_shader_);
  }
  if (transparent_sort_shader_) {
    GPU_shader_free(transparent_sort_shader_);
  }
  if (transparent_mask_shader_) {
    GPU_shader_free(transparent_mask_shader_);
  }
  if (compute_resources_shader_) {
    GPU_shader_free(compute_resources_shader_);
  }
  for (gpu::Texture *texture : acquired_textures) {
    /* Decrease refcount and free if 0. */
    GPU_texture_free(texture);
  }
}

void Manager::begin_sync(Object *object_active)
{
  /* Add 2 to always have a non-null number even in case of overflow. */
  sync_counter_ = (global_sync_counter_ += 2);

  matrix_buf.swap();
  bounds_buf.swap();
  infos_buf.swap();

  matrix_buf.current().trim_to_next_power_of_2(resource_len_);
  bounds_buf.current().trim_to_next_power_of_2(resource_len_);
  infos_buf.current().trim_to_next_power_of_2(resource_len_);
  attributes_buf.trim_to_next_power_of_2(attribute_len_);

  /* TODO: This means the reference is kept until further redraw or manager tear-down. Instead,
   * they should be released after each draw loop. But for now, mimics old DRW behavior. */
  for (gpu::Texture *texture : acquired_textures) {
    /* Decrease refcount and free if 0. */
    GPU_texture_free(texture);
  }

  acquired_textures.clear();
  deferred_textures_.clear();
  compute_objects_.clear();
  for (auto &binding : compute_grids_.values()) {
    binding->used = false;
    binding->pending_seconds = 0.0f;
  }
  transparent_resources_.clear();
  has_compute_transparency_ = false;
  layer_attributes.clear();

/* For some reason, if this uninitialized data pattern was enabled (ie release asserts enabled),
 * The viewport just gives up rendering objects on ARM64 devices. Possibly Mesa GLOn12-related. */
#if !defined(NDEBUG) && !defined(_M_ARM64)
  /* Detect uninitialized data. */
  memset(matrix_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*matrix_buf.current().data()));
  memset(bounds_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*bounds_buf.current().data()));
  memset(infos_buf.current().data(),
         0xF0,
         matrix_buf.current().size() * sizeof(*infos_buf.current().data()));
#endif
  resource_len_ = 0;
  attribute_len_ = 0;
  /* TODO(fclem): Resize buffers if too big, but with an hysteresis threshold. */

  this->object_active = object_active;

  /* Init the 0 resource. */
  resource_handle(float4x4::identity());
}

void Manager::sync_layer_attributes()
{
  /* Sort the attribute IDs - the shaders use binary search. */
  Vector<uint32_t> id_list;

  id_list.reserve(layer_attributes.size());

  for (uint32_t id : layer_attributes.keys()) {
    id_list.append(id);
  }

  std::ranges::sort(id_list);

  /* Look up the attributes. */
  int count = 0, size = layer_attributes_buf.end() - layer_attributes_buf.begin();

  for (uint32_t id : id_list) {
    if (layer_attributes_buf[count].sync(
            drw_get().scene, drw_get().view_layer, layer_attributes.lookup(id)))
    {
      /* Check if the buffer is full. */
      if (++count == size) {
        break;
      }
    }
  }

  layer_attributes_buf[0].buffer_length = count;
}

void Manager::load_deferred_textures()
{
  if (deferred_textures_.is_empty()) {
    return;
  }

  GPU_debug_group_begin("Texture Loading");

  /* Load files from disk in a multithreaded manner. Allow better parallelism. */
  threading::parallel_for(deferred_textures_.index_range(), 1, [&](const IndexRange range) {
    for (const int i : range) {
      DeferredTexture &deferred = *deferred_textures_[i];
      BKE_image_get_tile(deferred.image, 0);
      threading::isolate_task([&]() {
        ImBuf *imbuf = BKE_image_acquire_ibuf(deferred.image, deferred.image_user, nullptr);
        BKE_image_release_ibuf(deferred.image, imbuf, nullptr);
      });
    }
  });

  /* Avoid any leftover bind before GPU texture creation which could cause assert
   * about missing specialization constants. */
  GPU_shader_unbind();

  /* Upload to the GPU (create gpu::Texture). This part still requires a valid GPU context and
   * is not easily parallelized. */
  for (std::unique_ptr<DeferredTexture> &deferred : deferred_textures_) {
    const ImageGPUTextures textures = BKE_image_acquire_gpu_material_texture(
        deferred->image, deferred->image_user, deferred->use_tile_mapping, false);
    deferred->texture = textures.texture;
    deferred->tile_mapping = textures.tile_mapping;
    hold_texture(textures.texture);
    hold_texture(textures.tile_mapping);
  }

  GPU_debug_group_end();
}

void Manager::end_sync()
{
  GPU_debug_group_begin("Manager.end_sync");

  load_deferred_textures();

  sync_layer_attributes();

  matrix_buf.current().push_update();
  bounds_buf.current().push_update();
  infos_buf.current().push_update();
  attributes_buf.push_update();
  layer_attributes_buf.push_update();

  /* Useful for debugging the following resource finalize. But will trigger the drawing of the GPU
   * debug draw/print buffers for every frame. Not nice for performance. */
  // debug_bind();

  DRW_submission_start();

  compute_grids_finalize();
  compute_resources_finalize();

  /* Dispatch compute to finalize the resources on GPU. Save a bit of CPU time. */
  uint thread_groups = divide_ceil_u(resource_len_, DRW_FINALIZE_GROUP_SIZE);
  gpu::Shader *shader = DRW_shader_draw_resource_finalize_get();
  GPU_shader_bind(shader);
  GPU_shader_uniform_1i(shader, "resource_len", resource_len_);
  GPU_storagebuf_bind(matrix_buf.current(), GPU_shader_get_ssbo_binding(shader, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf.current(), GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
  GPU_storagebuf_bind(infos_buf.current(), GPU_shader_get_ssbo_binding(shader, "infos_buf"));
  GPU_compute_dispatch(shader, thread_groups, 1, 1);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);

  DRW_submission_end();

  GPU_debug_group_end();
}

void Manager::debug_bind()
{
  gpu::StorageBuf *gpu_buf = DebugDraw::get().gpu_draw_buf_get();
  if (gpu_buf == nullptr) {
    return;
  }
  GPU_storagebuf_bind(gpu_buf, DRW_DEBUG_DRAW_SLOT);
#ifndef DISABLE_DEBUG_SHADER_PRINT_BARRIER
  /* Add a barrier to allow multiple shader writing to the same buffer. */
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
#endif
}

void Manager::resource_bind()
{
  GPU_storagebuf_bind(matrix_buf.current(), DRW_OBJ_MAT_SLOT);
  GPU_storagebuf_bind(infos_buf.current(), DRW_OBJ_INFOS_SLOT);
  GPU_storagebuf_bind(attributes_buf, DRW_OBJ_ATTR_SLOT);
  GPU_uniformbuf_bind(layer_attributes_buf, DRW_LAYER_ATTR_UBO_SLOT);
}

uint64_t Manager::fingerprint_get()
{
  /* Covers new sync cycle, added resources and different #Manager. */
  return sync_counter_ | (uint64_t(resource_len_) << 32);
}

Manager::GridBinding::~GridBinding()
{
  if (metadata) {
    GPU_storagebuf_free(metadata);
  }
}

bool Manager::register_compute_grid(const ObjectRef &ref,
                                    const nodes::compute::CompileGridResult &compiled,
                                    float frame,
                                    std::string &error)
{
  uint64_t fingerprint = 1469598103934665603ull;
  auto mix = [&](uint32_t value) { fingerprint = (fingerprint ^ value) * 1099511628211ull; };
  auto scalar = [&](float value) { mix(std::bit_cast<uint32_t>(value)); };
  const auto &config = compiled.program.config;
  mix(config.width); mix(config.height); scalar(config.cell_size); scalar(config.max_step);
  scalar(config.cfl); mix(config.max_substeps); mix(compiled.start_frame);
  for (const auto &phase : compiled.program.phases) {
    mix(phase.output); mix(phase.speed);
    for (const auto &expression : phase.expressions) {
      mix(uint(expression.input)); mix(expression.offset.x); mix(expression.offset.y);
      mix(expression.reflection_mask); mix(uint(expression.expression.op));
      mix(expression.expression.a); mix(expression.expression.b); mix(expression.expression.c);
      for (int component = 0; component < 4; component++) { scalar(expression.expression.value[component]); }
    }
  }
  for (const float4 &value : compiled.initial) {
    for (int component = 0; component < 4; component++) { scalar(value[component]); }
  }
  const ObjectKey key(ref, 0);
  auto &entry = compute_grids_.lookup_or_add_cb(key, []() { return std::make_unique<GridBinding>(); });
  GridBinding &binding = *entry;
  const bool reset_edge = compiled.reset && !binding.reset_requested;
  const bool restart = !binding.initialized || binding.fingerprint != fingerprint ||
                       frame < binding.last_frame || reset_edge;
  if (restart) {
    if (!binding.runtime.initialize(compiled.program, compiled.initial.as_span())) {
      error = binding.runtime.error();
      binding.initialized = false;
      return false;
    }
    binding.fingerprint = fingerprint;
    binding.last_frame = float(compiled.start_frame);
    binding.initialized = true;
    const uint4 dimensions(config.width, config.height, 1u, config.width * config.height);
    const float4 spacing(config.cell_size, 0.0f, 0.0f, 0.0f);
    struct Metadata { uint4 dimensions; float4 spacing; } metadata{dimensions, spacing};
    if (!binding.metadata) {
      binding.metadata = GPU_storagebuf_create_ex(sizeof(metadata), &metadata, GPU_USAGE_DYNAMIC, "ComputeGridMetadata");
    }
    else {
      GPU_storagebuf_update(binding.metadata, &metadata);
    }
    if (!binding.metadata) {
      error = "Could not allocate grid sampling metadata";
      return false;
    }
  }
  binding.used = true;
  binding.reset_requested = compiled.reset;
  if (!compiled.paused && !reset_edge && frame > binding.last_frame && frame >= compiled.start_frame) {
    binding.pending_seconds = (frame - binding.last_frame) * compiled.delta;
  }
  binding.last_frame = frame;
  binding.state = binding.runtime.state();
  binding.status = binding.runtime.status();
  return true;
}

void Manager::compute_grids_finalize()
{
  for (auto &entry : compute_grids_.values()) {
    GridBinding &binding = *entry;
    if (!binding.used || !binding.initialized) {
      continue;
    }
    if (binding.pending_seconds > 0.0f && !binding.runtime.advance(binding.pending_seconds)) {
      fprintf(stderr, "Compute Grid: %s\n", binding.runtime.error().c_str());
      binding.initialized = false;
      continue;
    }
    binding.pending_seconds = 0.0f;
    binding.state = binding.runtime.state();
    binding.status = binding.runtime.status();
  }
}

PassMain::Sub *Manager::bind_compute_grid(PassMain::Sub *pass, const ObjectRef &ref)
{
  if (!pass) { return nullptr; }
  auto *entry = compute_grids_.lookup_ptr(ObjectKey(ref, 0));
  if (!entry || !(*entry)->used || !(*entry)->initialized) { return pass; }
  GridBinding &binding = **entry;
  PassMain::Sub &sub = pass->sub("Object Compute Grid");
  sub.bind_ssbo("compute_grid_state", &binding.state);
  sub.bind_ssbo("compute_grid_metadata", &binding.metadata);
  return &sub;
}

Manager::ComputeObjectResources *Manager::compute_resource_handle(
    const ObjectRef &ref,
    nodes::compute::Program program,
    ResourceHandleRange source,
    float inflate_bounds,
    const compute::Runtime::Context &context,
    std::string &error)
{
  uint capacity = 0;
  if (ref.instances_count() > 4096 || program.outputs.is_empty()) {
    error = "Compute Instances requires outputs and at most 4096 source instances";
    return nullptr;
  }
  for (uint root : program.outputs) {
    if (root >= program.capacities.size()) {
      error = "Compute Instances has an invalid output stream";
      return nullptr;
    }
    capacity += program.capacities[root];
  }
  if (capacity == 0 || capacity > 65536 || program.geometries.size() > 16 ||
      uint64_t(capacity) * uint64_t(program.geometries.size() + 1) * 2 > 65536)
  {
    error = "Compute Instances geometry/sign resource ranges exceed the explicit 65536 slot budget";
    return nullptr;
  }
  Vector<Object *> geometry_objects;
  geometry_objects.append(ref.object);
  for (const nodes::compute::GeometrySource &geometry : program.geometries) {
    if (!geometry.object || geometry.object->type != OB_MESH) {
      error = "Compute Instances requires prepared mesh LOD source objects";
      return nullptr;
    }
    geometry_objects.append(geometry.object);
  }
  for (Object *object : geometry_objects) {
    if (!BKE_object_boundbox_get(object)) {
      error = "Compute Instances source mesh has no valid local bounds";
      return nullptr;
    }
  }
  if (!compute_resources_shader_) {
    compute_resources_shader_ = GPU_shader_create_from_info_name("draw_compute_resources");
    compute_disabled_visibility_shader_ = GPU_shader_create_from_info_name("draw_compute_disabled_visibility");
  }
  if (!compute_resources_shader_ || !compute_disabled_visibility_shader_) {
    error = "Failed to compile compute instance Manager resource scatter shader";
    return nullptr;
  }
  auto data = std::make_unique<ComputeObjectResources>();
  data->program = std::move(program);
  data->context = context;
  data->capacity = capacity;
  data->shadow_normal_offset = ref.object->shadow_terminator_normal_offset;
  for (int i : IndexRange(ref.instances_count())) {
    compute::Instance seed{};
    seed.transform = ref.object_to_world(i);
    const uint64_t key = ObjectKey(ref, i).hash();
    const uint stable_id = uint(key) ^ uint(key >> 32);
    seed.identity = uint4(stable_id, 0, source.sub_handle(i).index(), 0);
    seed.geometry = uint4(uint(-1), 0, 0, 0);
    const Bounds<float3> local = *BKE_object_boundbox_get(ref.object);
    seed.bounds_min = float4(local.min, 0.0f);
    seed.bounds_max = float4(local.max, 0.0f);
    data->seeds.append(seed);
  }
  for (const int g : geometry_objects.index_range()) {
    ComputeGeometryResources geometry;
    geometry.object = geometry_objects[g];
    geometry.geometry_id = g == 0 ? uint(-1) : uint(g - 1);
    geometry.inflate_bounds = inflate_bounds;
    geometry.local_bounds = {};
    geometry.local_bounds.sync(*geometry.object, inflate_bounds);
    for (int sign = 0; sign < 2; sign++) {
      const uint start = resource_len_;
      for (uint i = 0; i < capacity; i++) {
        matrix_buf.current().get_or_resize(resource_len_).sync(float4x4::identity());
        ObjectBounds &bounds = bounds_buf.current().get_or_resize(resource_len_);
        bounds = {};
        bounds.bounding_sphere.w = -3.0f;
        infos_buf.current().get_or_resize(resource_len_).sync();
        resource_len_++;
      }
      ResourceHandleRange range(ResourceHandle(start, sign != 0), capacity);
      (sign ? geometry.negative : geometry.positive) = range;
    }
    data->geometries.append(geometry);
  }
  ComputeObjectResources *result = data.get();
  compute_objects_.append(std::move(data));
  return result;
}

void Manager::compute_resources_finalize()
{
  for (const std::unique_ptr<ComputeObjectResources> &data : compute_objects_) {
    if (!data->runtime.evaluate(data->program, data->seeds.as_span(), data->context)) {
      fprintf(stderr, "Compute Instances: %s\n", data->runtime.error().c_str());
      continue;
    }
    for (const ComputeGeometryResources &geometry : data->geometries) {
      for (int sign = 0; sign < 2; sign++) {
        const ResourceHandleRange range = sign ? geometry.negative : geometry.positive;
        gpu::Shader *shader = compute_resources_shader_;
        GPU_shader_bind(shader);
        GPU_shader_uniform_1i(shader, "output_stream", data->runtime.output_stream());
        GPU_shader_uniform_1i(shader, "geometry_id", geometry.geometry_id);
        GPU_shader_uniform_1i(shader, "negative", sign);
        GPU_shader_uniform_1i(shader, "resource_start", range.sub_handle(0).index());
        GPU_shader_uniform_1i(shader, "resource_capacity", data->capacity);
        GPU_shader_uniform_1f(shader, "normal_offset", data->shadow_normal_offset);
        const float4 *corners = geometry.local_bounds.bounding_corners;
        GPU_shader_uniform_3fv(shader, "bounds_min", corners[0]);
        const float3 bounds_max(corners[1].x, corners[2].y, corners[3].z);
        GPU_shader_uniform_3fv(shader, "bounds_max", bounds_max);
        GPU_storagebuf_bind(data->runtime.records(), GPU_shader_get_ssbo_binding(shader, "compute_records"));
        GPU_storagebuf_bind(data->runtime.stream_headers(), GPU_shader_get_ssbo_binding(shader, "compute_headers"));
        GPU_storagebuf_bind(matrix_buf.current(), GPU_shader_get_ssbo_binding(shader, "matrix_buf"));
        GPU_storagebuf_bind(bounds_buf.current(), GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
        GPU_storagebuf_bind(infos_buf.current(), GPU_shader_get_ssbo_binding(shader, "infos_buf"));
        GPU_compute_dispatch(shader, 1, 1, 1);
        GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
      }
    }
  }
}

ResourceHandleRange Manager::unique_handle_for_sculpt(const ObjectRef &ref)
{
  if (ref.sculpt_handle_.is_valid()) {
    return ref.sculpt_handle_;
  }
  const bke::pbvh::Tree &pbvh = *bke::object::pbvh_get(*ref.object);
  const Bounds<float3> bounds = bke::pbvh::bounds_get(pbvh);
  const float3 center = math::midpoint(bounds.min, bounds.max);
  const float3 half_extent = bounds.max - center;
  /* WORKAROUND: Instead of breaking const correctness everywhere, we only break it for this. */
  const_cast<ObjectRef &>(ref).sculpt_handle_ = resource_handle(
      ref, nullptr, &center, &half_extent);
  return ref.sculpt_handle_;
}

void Manager::compute_visibility(View &view)
{
  bool freeze_culling = (USER_DEVELOPER_TOOL_TEST(&U, use_viewport_debug) && drw_get().v3d &&
                         (drw_get().v3d->debug_flag & V3D_DEBUG_FREEZE_CULLING) != 0);

  BLI_assert_msg(view.manager_fingerprint_ != this->fingerprint_get(),
                 "Resources did not changed, no need to update");

  view.manager_fingerprint_ = this->fingerprint_get();

  view.bind();
  view.compute_visibility(
      bounds_buf.current(), infos_buf.current(), resource_len_, freeze_culling);
  if (!compute_objects_.is_empty()) {
    gpu::Shader *shader = compute_disabled_visibility_shader_;
    GPU_shader_bind(shader);
    GPU_shader_uniform_1i(shader, "resource_len", resource_len_);
    GPU_shader_uniform_1i(shader, "visibility_word_per_draw", view.visibility_word_per_draw());
    GPU_storagebuf_bind(bounds_buf.current(), GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
    GPU_storagebuf_bind(view.visibility_buf_, GPU_shader_get_ssbo_binding(shader, "visibility_buf"));
    GPU_compute_dispatch(shader, divide_ceil_u(resource_len_, 64), 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  }
}

void Manager::ensure_visibility(View &view)
{
  if (view.manager_fingerprint_ != this->fingerprint_get()) {
    compute_visibility(view);
  }
}

void Manager::register_transparent_resources(ResourceHandleRange range, bool computed)
{
  has_compute_transparency_ |= computed;
  for (ResourceID id : range.id_range()) {
    if (!transparent_resources_.contains(id.index())) {
      transparent_resources_.append(id.index());
    }
  }
}

bool Manager::transparent_resource_budget_valid() const
{
  return !has_compute_transparency_ ||
         transparent_resources_.size() <= compute_transparency_capacity;
}

void Manager::submit_transparent(PassSortable &pass, View &view)
{
  if (!has_compute_transparency_) {
    submit(pass, view);
    return;
  }
  if (!transparent_resource_budget_valid()) {
    fprintf(stderr, "Compute transparency exceeds the explicit 4096 resource slot budget\n");
    return;
  }
  if (pass.is_empty() || transparent_resources_.is_empty()) {
    return;
  }
  if (!transparent_sort_shader_) {
    transparent_sort_shader_ = GPU_shader_create_from_info_name("draw_compute_transparent_sort");
    transparent_mask_shader_ = GPU_shader_create_from_info_name("draw_compute_transparent_mask");
  }
  if (!transparent_sort_shader_ || !transparent_mask_shader_) {
    fprintf(stderr, "Failed to compile GPU-ranked transparency shaders\n");
    return;
  }
  ensure_visibility(view);
  pass.sort();
  const uint count = transparent_resources_.size();
  transparent_ids_buf_.resize(count);
  for (uint i = 0; i < count; i++) {
    transparent_ids_buf_[i] = transparent_resources_[i];
  }
  transparent_ids_buf_.push_update();
  transparent_rank_buf_.resize(count);
  GPU_storagebuf_clear(transparent_rank_buf_, 0xFFFFFFFFu);
  gpu::Shader *sort_shader = transparent_sort_shader_;
  GPU_shader_bind(sort_shader);
  GPU_shader_uniform_1i(sort_shader, "candidate_count", count);
  GPU_shader_uniform_mat4(sort_shader, "view_matrix", view.viewmat().ptr());
  GPU_storagebuf_bind(matrix_buf.current(), GPU_shader_get_ssbo_binding(sort_shader, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf.current(), GPU_shader_get_ssbo_binding(sort_shader, "bounds_buf"));
  GPU_storagebuf_bind(transparent_ids_buf_, GPU_shader_get_ssbo_binding(sort_shader, "candidate_ids"));
  GPU_storagebuf_bind(transparent_rank_buf_, GPU_shader_get_ssbo_binding(sort_shader, "ranked_ids"));
  GPU_compute_dispatch(sort_shader, divide_ceil_u(count, 64), 1, 1);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  const uint words = view.visibility_buf_.size();
  transparent_visibility_buf_.resize(words);
  for (uint rank = 0; rank < count; rank++) {
    gpu::Shader *mask = transparent_mask_shader_;
    GPU_shader_bind(mask);
    GPU_shader_uniform_1i(mask, "rank_index", rank);
    GPU_shader_uniform_1i(mask, "word_count", words);
    GPU_shader_uniform_1i(mask, "visibility_word_per_draw", view.visibility_word_per_draw());
    GPU_storagebuf_bind(view.visibility_buf_, GPU_shader_get_ssbo_binding(mask, "source_visibility"));
    GPU_storagebuf_bind(transparent_rank_buf_, GPU_shader_get_ssbo_binding(mask, "ranked_ids"));
    GPU_storagebuf_bind(transparent_visibility_buf_, GPU_shader_get_ssbo_binding(mask, "rank_visibility"));
    GPU_compute_dispatch(mask, divide_ceil_u(words, 64), 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
    pass.draw_commands_buf_.generate_commands(pass.headers_, pass.commands_,
                                              transparent_visibility_buf_,
                                              view.visibility_word_per_draw(), view.view_len_,
                                              pass.use_custom_ids);
    pass.manager_fingerprint_ = fingerprint_get();
    pass.view_fingerprint_ = view.fingerprint_get();
    submit_only(pass, view);
  }
}

void Manager::generate_commands(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  BLI_assert_msg((pass.manager_fingerprint_ != this->fingerprint_get()) ||
                     (pass.view_fingerprint_ != view.fingerprint_get()),
                 "Resources and view did not changed no need to update");
  BLI_assert_msg((view.manager_fingerprint_ == this->fingerprint_get()) &&
                     (view.fingerprint_get() != 0),
                 "Resources or view changed, but compute_visibility was not called");

  pass.manager_fingerprint_ = this->fingerprint_get();
  pass.view_fingerprint_ = view.fingerprint_get();

  pass.draw_commands_buf_.generate_commands(pass.headers_,
                                            pass.commands_,
                                            view.get_visibility_buffer(),
                                            view.visibility_word_per_draw(),
                                            view.view_len_,
                                            pass.use_custom_ids);
}

void Manager::generate_commands(PassSortable &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  pass.sort();
  generate_commands(static_cast<PassMain &>(pass), view);
}

void Manager::generate_commands(PassSimple &pass)
{
  if (pass.is_empty()) {
    return;
  }

  BLI_assert_msg(pass.manager_fingerprint_ != this->fingerprint_get(),
                 "Resources did not changed since last generate_command, no need to update");
  pass.manager_fingerprint_ = this->fingerprint_get();

  pass.draw_commands_buf_.generate_commands(pass.headers_, pass.commands_, pass.sub_passes_);
}

void Manager::warm_shader_specialization(PassMain &pass)
{
  if (pass.is_empty()) {
    return;
  }
  command::RecordingState state;
  pass.warm_shader_specialization(state);
}

void Manager::warm_shader_specialization(PassSimple &pass)
{
  if (pass.is_empty()) {
    return;
  }
  command::RecordingState state;
  pass.warm_shader_specialization(state);
}

void Manager::submit_only(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  BLI_assert_msg(view.manager_fingerprint_ != 0, "compute_visibility was not called on this view");
  BLI_assert_msg(view.manager_fingerprint_ == this->fingerprint_get(),
                 "Resources changed since last compute_visibility");
  BLI_assert_msg(pass.manager_fingerprint_ != 0, "generate_command was not called on this pass");
  BLI_assert_msg(pass.manager_fingerprint_ == this->fingerprint_get(),
                 "Resources changed since last generate_command");
  /* The function generate_commands needs to be called for each view this pass is going to be
   * submitted with. This is because the commands are stored inside the pass and not per view. */
  BLI_assert_msg(pass.view_fingerprint_ == view.fingerprint_get(),
                 "View have changed since last generate_commands or "
                 "submitting with a different view");

  debug_bind();

  command::RecordingState state;
  state.inverted_view = view.is_inverted();

  view.bind();
  pass.draw_commands_buf_.bind(state);

  resource_bind();

  pass.submit(state);

  state.cleanup();
}

void Manager::submit(PassMain &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  if (view.manager_fingerprint_ != this->fingerprint_get()) {
    compute_visibility(view);
  }

  if (pass.manager_fingerprint_ != this->fingerprint_get() ||
      pass.view_fingerprint_ != view.fingerprint_get())
  {
    generate_commands(pass, view);
  }

  this->submit_only(pass, view);
}

void Manager::submit(PassSortable &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  pass.sort();

  this->submit(static_cast<PassMain &>(pass), view);
}

void Manager::submit(PassSimple &pass, bool inverted_view)
{
  if (pass.is_empty()) {
    return;
  }

  if (!pass.has_generated_commands()) {
    generate_commands(pass);
  }

  debug_bind();

  command::RecordingState state;
  state.inverted_view = inverted_view;

  pass.draw_commands_buf_.bind(state);

  resource_bind();

  pass.submit(state);

  state.cleanup();
}

void Manager::submit(PassSimple &pass, View &view)
{
  if (pass.is_empty()) {
    return;
  }

  debug_bind();

  view.bind();

  this->submit(pass, view.is_inverted());
}

Manager::SubmitDebugOutput Manager::submit_debug(PassSimple &pass, View &view)
{
  submit(pass, view);

  pass.draw_commands_buf_.resource_id_buf_.read();

  Manager::SubmitDebugOutput output;
  output.resource_id = {pass.draw_commands_buf_.resource_id_buf_.data(),
                        pass.draw_commands_buf_.resource_id_count_};
  /* There is no visibility data for PassSimple. */
  output.visibility = {static_cast<uint *>(view.get_visibility_buffer().data()), 0};
  return output;
}

Manager::SubmitDebugOutput Manager::submit_debug(PassMain &pass, View &view)
{
  submit(pass, view);

  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);

  pass.draw_commands_buf_.resource_id_buf_.read();
  view.get_visibility_buffer().read();

  Manager::SubmitDebugOutput output;
  output.resource_id = {pass.draw_commands_buf_.resource_id_buf_.data(),
                        pass.draw_commands_buf_.resource_id_count_};
  output.visibility = {static_cast<uint *>(view.get_visibility_buffer().data()),
                       divide_ceil_u(resource_len_, 32)};
  return output;
}

Manager::DataDebugOutput Manager::data_debug()
{
  matrix_buf.current().read();
  bounds_buf.current().read();
  infos_buf.current().read();

  Manager::DataDebugOutput output;
  output.matrices = {matrix_buf.current().data(), resource_len_};
  output.bounds = {bounds_buf.current().data(), resource_len_};
  output.infos = {infos_buf.current().data(), resource_len_};
  return output;
}

}  // namespace blender::draw
