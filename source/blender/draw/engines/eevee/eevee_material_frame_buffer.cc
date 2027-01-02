/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <algorithm>
#include <bit>
#include <climits>
#include <cstdio>
#include <cstdlib>

#include "BLI_map.hh"
#include "GPU_capabilities.hh"
#include "GPU_compute.hh"
#include "GPU_state.hh"
#include "GPU_vertex_field.hh"
#include "eevee_instance.hh"
#include "eevee_vertex_field_topology.hh"

namespace blender::eevee {

static constexpr int max_partial_groups = 1024;

MaterialFrameBuffer::MaterialFrameBuffer() = default;

MaterialFrameBuffer::~MaterialFrameBuffer()
{
  begin_sync();
  if (partial_) {
    GPU_storagebuf_free(partial_);
  }
  if (zero_points_) {
    GPU_storagebuf_free(zero_points_);
    GPU_storagebuf_free(zero_vertices_);
  }
}

void MaterialFrameBuffer::set_history(MaterialFrameBufferHistory *history)
{
  history_ = history;
}

void MaterialFrameBuffer::begin_frame(const int frame)
{
  captured_ = false;
  zones_captured_ = false;
  if (history_) {
    history_->begin_frame(frame);
  }
}

void MaterialFrameBuffer::begin_sync()
{
  topologies_.remove_if([](auto item) {
    MaterialFrameBufferTopology &topology = *item.value;
    if (!topology.used) {
      return true;
    }
    topology.used = false;
    for (auto &input : topology.inputs) {
      if (!input.used) {
        input.buffer.reset();
        input.owners.reset();
      }
      input.used = false;
    }
    return false;
  });
  for (gpu::StorageBuf *buffer : point_buffers_) {
    GPU_storagebuf_free(buffer);
  }
  point_buffers_.clear();
  targets_.clear();
  normal_targets_.clear();
  zones_.clear();
  zones_evaluated_ = false;
  evaluated_ = false;
}

MaterialFrameBufferTopology &MaterialFrameBuffer::topology_for(const uint32_t object_uid,
                                                              const Mesh &mesh,
                                                              const int slots)
{
  auto &entry = topologies_.lookup_or_add_default(object_uid);
  if (!entry || !entry->matches(mesh, slots)) {
    entry = std::make_unique<MaterialFrameBufferTopology>(mesh, slots);
  }
  entry->used = true;
  return *entry;
}

void MaterialFrameBuffer::ensure_empty_buffers()
{
  if (!zero_points_) {
    const float4 zeros[3] = {};
    zero_points_ = GPU_storagebuf_create_ex(
        sizeof(float4), zeros, GPU_USAGE_STATIC, "EEVEE Empty State Output");
    zero_vertices_ = GPU_storagebuf_create_ex(
        sizeof(zeros), zeros, GPU_USAGE_STATIC, "EEVEE Empty State Input");
  }
}

void MaterialFrameBuffer::bind_instance(draw::PassMain::Sub &pass,
                                        const InstanceFieldBinding &binding)
{
  ensure_empty_buffers();
  pass.bind_ssbo("matbuf_read", binding.buffer ? binding.buffer : zero_vertices_);
  pass.push_constant("matbuf_config", binding.buffer ? binding.mapping : int2(0));
  if (binding.state) {
    pass.bind_ssbo("instance_state", binding.state);
    pass.push_constant("instance_level", 0);
  }
}

/* Each zone is compiled separately. Resolve its local slots before allocating the source. */
static Vector<int> merge_instance_fields(Span<InstanceFieldBinding *> consumers,
                                         Span<const GPUFrameBufferState> states,
                                         MutableSpan<GPUVertexFieldUsage> usage,
                                         bool &current)
{
  Vector<int> mapping;
  if (consumers.is_empty()) {
    return mapping;
  }
  Map<StringRef, int> float_sources;
  Map<StringRef, int> vector_sources;
  for (const GPUFrameBufferState &state : states) {
    if (state.is_instance || !state.valid || state.writers != 1) {
      continue;
    }
    Map<StringRef, int> &sources = state.type == GPUFrameBufferStateType::Float ? float_sources :
                                                                           vector_sources;
    if (!sources.contains(state.name)) {
      sources.add_new(state.name, state.slot);
    }
  }
  for (InstanceFieldBinding *zone : consumers) {
    const auto reads = GPU_material_frame_buffers(zone->material);
    const auto needs = GPU_vertex_field_usage(zone->material);
    zone->mapping = int2(int(mapping.size()), int(reads.size()));
    for (const GPUFrameBufferState &read : reads) {
      if (read.is_instance) {
        mapping.append(-1);
        continue;
      }
      const Map<StringRef, int> &sources = read.type == GPUFrameBufferStateType::Float ? float_sources :
                                                                                           vector_sources;
      const int source = read.valid ? sources.lookup_default(read.name, -1) : -1;
      if (source != -1) {
        const GPUVertexFieldUsage &request = needs[read.slot];
        GPUVertexFieldUsage &merged = usage[source];
        merged.current_points |= request.current_points;
        merged.current_statistics |= request.current_statistics;
        merged.previous_points |= request.previous_points;
        merged.previous_statistics |= request.previous_statistics;
        current |= request.current_points || request.current_statistics;
      }
      mapping.append(source);
    }
  }
  return mapping;
}

void MaterialFrameBuffer::draw(draw::PassMain::Sub &pass,
                               GPUMaterial *material,
                               draw::Batch &geometry,
                               const draw::ResourceHandleRange handle,
                               const MaterialFrameBufferKey &key,
                               MaterialFrameBufferTopology *topology,
                               const Span<int> corner_verts,
                               const Span<InstanceFieldBinding *> consumers,
                               draw::PassMain::Sub *screen_pass)
{
  gpu::Shader *shader = GPU_material_flag_get(material, GPU_MATFLAG_FRAME_BUFFER) ?
                            GPU_material_get_shader(material) :
                            nullptr;
  const bool source = shader && GPU_shader_get_uniform(shader, "matbuf_evaluate") != -1;
  if (!source && consumers.is_empty()) {
    pass.draw(&geometry, handle);
    if (screen_pass) {
      screen_pass->draw(&geometry, handle);
    }
    return;
  }
  ensure_empty_buffers();
  gpu::StorageBuf *input = zero_vertices_;
  const auto states = source ? GPU_material_frame_buffers(material) : Span<const GPUFrameBufferState>();
  const auto schedule = source ? GPU_vertex_field_levels(material) : Span<int>();
  bool current = !schedule.is_empty();
  Vector<GPUVertexFieldUsage> usage;
  if (source) {
    usage.extend(GPU_vertex_field_usage(material));
  }
  const Vector<int> mapping = merge_instance_fields(consumers, states, usage.as_mutable_span(), current);
  int2 config(0);
  const int points_num = topology ? topology->points_num : 0;
  const int corners_num = int(corner_verts.size());
  const int64_t state_records = int64_t(points_num) * states.size();
  const bool previous = history_ && std::any_of(usage.begin(), usage.end(), [](const auto &field) {
    return field.previous_points;
  });
  /* Keep all mutable records before the immutable mesh data. Offsets are in float4s. */
  const int64_t meta_base = 3;
  const int64_t mapping_base = meta_base + states.size();
  const int64_t statistics_base = mapping_base + mapping.size();
  const int64_t previous_base = statistics_base + states.size();
  const int64_t current_base = previous_base + (previous ? state_records : 0);
  const int64_t current_stats = current_base + state_records;
  const int64_t corner_base = current ? current_stats + states.size() : current_base;
  const int64_t adjacency_base = corner_base + corners_num;
  const int64_t neighbor_base = adjacency_base + points_num;
  const int64_t records_num = neighbor_base + (topology ? topology->neighbors.size() : 0);
  if ((history_ || current || !consumers.is_empty()) && points_num > 0 && corners_num > 0 &&
      topology->adjacency.size() == points_num && records_num <= INT_MAX &&
      uint64_t(records_num) * sizeof(float4) <= GPU_max_storage_buffer_size() &&
      uint64_t(state_records) * sizeof(float4) <= GPU_max_storage_buffer_size())
  {
    const auto bits = [](int value) { return std::bit_cast<float>(uint32_t(value)); };
    const auto record = [&](int x, int y = 0, int z = 0, int w = 0) {
      return float4(bits(x), bits(y), bits(z), bits(w));
    };
    auto &cached = topology->inputs[key.material_slot];
    cached.used = true;
    /* A fixed topology has a fixed suffix size, even when the node graph changes. */
    const bool reuse = cached.buffer && cached.records == records_num &&
                       corner_base <= UINT_MAX / sizeof(float4);
    Vector<float4> packed(reuse ? corner_base : records_num, float4(0.0f));
    for (const int64_t i : mapping.index_range()) {
      packed[mapping_base + i] = record(mapping[i]);
    }
    const bool capture = !captured_ && history_ && history_->needs_capture();
    Vector<int2> history_offsets(states.size(), int2(-1));
    int history_size = 0;
    Vector<MaterialFrameBufferKey> keys;
    Vector<int> levels;
    int last_level = -1;
    packed[0] = record(points_num, corners_num, int(states.size()), current ? int(current_base) : 0);
    packed[1] = record(int(meta_base), previous ? int(previous_base) : 0,
                       int(corner_base), int(adjacency_base));
    packed[2] = record(int(neighbor_base), int(topology->neighbors.size()), int(statistics_base),
                       current ? int(current_stats) : 0);
    for (const GPUFrameBufferState &state : states) {
      MaterialFrameBufferKey state_key = key;
      state_key.buffer_name = state.name;
      state_key.buffer_type = int(state.type);
      keys.append(state_key);
      const int level = !schedule.is_empty() ? schedule[state.slot] :
                                  (state.valid && state.writers == 1 ? 0 : -1);
      levels.append(level);
      last_level = std::max(last_level, level);
      packed[meta_base + state.slot] = record(int(state.type), state.writers, state.valid, level + 1);
      const GPUVertexFieldUsage &field = usage[state.slot];
      if (capture && level >= 0) {
        if (field.previous_points) {
          history_offsets[state.slot].x = history_size;
          history_size += points_num;
        }
        if (field.previous_statistics) {
          history_offsets[state.slot].y = history_size++;
        }
      }
      if (history_ && state.valid && (field.previous_points || field.previous_statistics)) {
        const MaterialFrameBufferSnapshot *snapshot = history_->previous(state_key);
        if (snapshot) {
          if (field.previous_points && snapshot->points.size() == points_num) {
            packed.as_mutable_span()
                .slice(previous_base + int64_t(state.slot) * points_num, points_num)
                .copy_from(snapshot->points.as_span());
          }
          packed[statistics_base + state.slot] = float4(snapshot->statistics,
                                                       bits(snapshot->valid_count));
        }
      }
    }
    if (reuse) {
      /* GPU_storagebuf_update uploads the full allocation on some backends. */
      const auto prefix = gpu::VertBuf::from_span(packed.as_span());
      GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
      GPU_storagebuf_copy_sub_from_vertbuf(
          cached.buffer.get(), prefix.get(), 0, 0, uint(packed.size() * sizeof(float4)));
    }
    else {
      const Span<int> point_corners = topology->slot_point_corners[key.material_slot];
      const Span<int2> adjacency = topology->adjacency;
      const Span<int> neighbors = topology->neighbors;
      for (const int corner : corner_verts.index_range()) {
        const int point = corner_verts[corner];
        packed[corner_base + corner] = record(point, point_corners[point] == corner);
      }
      for (const int point : adjacency.index_range()) {
        packed[adjacency_base + point] = record(adjacency[point].x, adjacency[point].y);
      }
      for (const int64_t i : neighbors.index_range()) {
        packed[neighbor_base + i] = record(neighbors[i]);
      }
      cached.buffer.reset(GPU_storagebuf_create_ex(
          packed.size() * sizeof(float4), packed.data(), GPU_USAGE_DYNAMIC, "EEVEE Vertex Fields"));
      cached.records = records_num;
    }
    input = cached.buffer.get();
    for (InstanceFieldBinding *zone : consumers) {
      zone->buffer = input;
      zone->mapping.x += int(mapping_base);
    }
    config = int2(corners_num, int(states.size()));
    if (last_level >= 0 && (current || history_size > 0)) {
      /* Keep original corner IDs for attribute fetches and write exactly once per point
       * owned by this material. The output is cleared for all other points. */
      if (!cached.owners) {
        GPUIndexBufBuilder builder;
        GPU_indexbuf_init(&builder, GPU_PRIM_POINTS, points_num, corners_num);
        for (const int corner : topology->slot_point_corners[key.material_slot]) {
          if (corner >= 0) {
            GPU_indexbuf_add_point_vert(&builder, corner);
          }
        }
        cached.owners.reset(GPU_indexbuf_build(&builder));
      }
      if (!partial_) {
        partial_ = GPU_storagebuf_create_ex(max_partial_groups * sizeof(float4), nullptr,
                                            GPU_USAGE_DYNAMIC, "Vertex Field Partials");
      }
      gpu::StorageBuf *history_data = zero_points_;
      if (history_size > 0) {
        history_data = GPU_storagebuf_create_ex(history_size * sizeof(float4), nullptr,
                                                GPU_USAGE_DYNAMIC, "Vertex Field History");
        point_buffers_.append(history_data);
      }
      gpu::StorageBuf *output = GPU_storagebuf_create_ex(
          state_records * sizeof(float4), nullptr, GPU_USAGE_DYNAMIC, "EEVEE Packed Next States");
      GPU_storagebuf_clear_to_zero(output);
      point_buffers_.append(output);
      targets_.append({std::move(keys), std::move(levels), std::move(usage), last_level,
                       current ? int(current_base) : 0, current ? int(current_stats) : 0,
                       std::move(history_offsets), history_size, history_data, points_num, corners_num,
                       cached.owners.get(), material, &geometry, handle, input, output});
    }
  }
  /* Evaluate vertex fields only once. All screen stages read this same object snapshot. */
  auto draw_surface = [&](draw::PassMain::Sub &target) {
    if (!source) {
      target.draw(&geometry, handle);
      return;
    }
    draw::PassMain::Sub &object_pass = target.sub("MaterialFrameBuffer");
    object_pass.bind_ssbo("matbuf_read", input);
    object_pass.bind_ssbo("matbuf_write", zero_points_);
    object_pass.push_constant("matbuf_config", config);
    object_pass.push_constant("matbuf_evaluate", 0);
    object_pass.draw(&geometry, handle);
  };
  draw_surface(pass);
  if (screen_pass) {
    draw_surface(*screen_pass);
  }
}

void MaterialFrameBuffer::evaluate(Instance &inst, draw::View &view, const bool before_shading)
{
  if (targets_.is_empty() || (before_shading ? evaluated_ : captured_)) {
    return;
  }
  for (Target &target : targets_) {
    if (before_shading != (target.current_base != 0)) {
      continue;
    }
    for (int level = 0; level <= target.last_level; level++) {
      evaluate_level(inst, view, target, level);
    }
    capture_history(target);
  }
  if (before_shading) {
    evaluated_ = true;
  }
  else {
    captured_ = true;
  }
}

void MaterialFrameBuffer::bind_normals(draw::PassMain::Sub &pass,
                                        GPUMaterial *material,
                                        draw::Batch &geometry,
                                        const draw::ResourceHandleRange handle,
                                        const InstanceFieldBinding &fields,
                                        const Span<int4> fans,
                                        const int count,
                                        draw::PassMain::Sub *depth_pass)
{
  const int corners = int(fans.size());
  /* Header per corner, original world positions, then one deformed layer per instance. */
  Vector<int4> records(int64_t(corners) * (count + 2), int4(0));
  records.as_mutable_span().take_front(corners).copy_from(fans);
  gpu::StorageBuf *positions = GPU_storagebuf_create_ex(
      records.size() * sizeof(int4), records.data(), GPU_USAGE_DYNAMIC, "Instance Smooth Fans");
  point_buffers_.append(positions);
  normal_targets_.append({material, &geometry, handle, fields, positions, corners, count});
  const int2 config(corners, handle.has_inverted_handedness() ? -1 : 1);
  pass.bind_ssbo("instance_fans", positions);
  pass.push_constant("fan_config", config);
  if (depth_pass) {
    depth_pass->bind_ssbo("instance_fans", positions);
    depth_pass->push_constant("fan_config", config);
  }
}

static gpu::Batch *corner_point_batch(draw::Batch &geometry, gpu::IndexBuf *indices = nullptr)
{
  /* VBOs are populated after sync. Borrow them without the triangle index buffer. */
  gpu::Batch *source = geometry.gpu_batch();
  gpu::Batch *batch = GPU_batch_create(GPU_PRIM_POINTS, source->verts[0], indices);
  for (int i = 1; i < GPU_BATCH_VBO_MAX_LEN; i++) {
    if (source->verts[i]) {
      GPU_batch_vertbuf_add(batch, source->verts[i], false);
    }
  }
  return batch;
}

void MaterialFrameBuffer::check_zone_count(const MaterialFrameBufferKey &zone, const int count)
{
  if (history_) {
    history_->check_zone_count(zone, count);
  }
}

void MaterialFrameBuffer::prepare_zone(const MaterialFrameBufferKey &key,
                                       InstanceFieldBinding &fields,
                                       draw::Batch &geometry,
                                       const draw::ResourceHandleRange handle,
                                       const int count,
                                       const bool smooth)
{
  ensure_empty_buffers();
  const auto states = GPU_material_frame_buffers(fields.material);
  const auto schedule = GPU_vertex_field_levels(fields.material);
  const auto usage = GPU_vertex_field_usage(fields.material);
  /* Previous and current blocks have distinct addresses. Only the private fields consume
   * per-instance storage. Local vertex slots use their object mapping instead. */
  int64_t length = 1 + states.size();
  for (const auto &state : states) {
    if (state.is_instance && state.valid && state.writers == 1) {
      length += int64_t(count) * (1 + int(usage[state.slot].previous_points));
    }
  }
  if (length > INT_MAX || uint64_t(length) * sizeof(float4) > GPU_max_storage_buffer_size()) {
    fprintf(stderr, "Instance state: zone %d exceeds storage buffer size.\n", key.zone_id);
    fields.state = zero_points_;
    return;
  }
  Vector<float4> packed(length, float4(0));
  const auto bits = [](int i) { return std::bit_cast<float>(i); };
  packed[0] = float4(bits(count), bits(int(states.size())), 0, 0);
  int offset = 1 + int(states.size());
  int levels = 0;
  Vector<int> history_offsets;
  for (const auto &state : states) {
    if (!state.is_instance || !state.valid || state.writers != 1) {
      continue;
    }
    const int slot = state.slot;
    const int level = schedule.is_empty() ? 1 : schedule[slot] + 1;
    if (level == 0) {
      continue;
    }
    levels = std::max(levels, level);
    const int current = offset;
    offset += count;
    int previous = 0;
    if (usage[slot].previous_points && history_) {
      MaterialFrameBufferKey field_key = key;
      field_key.buffer_name = state.name;
      field_key.buffer_type = int(state.type);
      previous = offset;
      offset += count;
      const auto *snapshot = history_->previous(field_key);
      if (snapshot && snapshot->points.size() == count) {
        packed.as_mutable_span().slice(previous, count).copy_from(snapshot->points.as_span());
      }
      if (history_offsets.is_empty()) {
        history_offsets = Vector<int>(states.size(), -1);
      }
      history_offsets[slot] = current;
    }
    packed[1 + slot] = float4(bits(previous), bits(current), bits(level), bits(int(state.type)));
  }
  fields.state = GPU_storagebuf_create_ex(
      length * sizeof(float4), packed.data(), GPU_USAGE_DYNAMIC, "EEVEE Instance State");
  point_buffers_.append(fields.state);
  if (levels > 0) {
    NormalTarget draw{fields.material, &geometry, handle, fields, smooth ? zero_points_ : nullptr, 1, count};
    zones_.append({draw, key, std::move(history_offsets), int(length), levels});
  }
}

void MaterialFrameBuffer::evaluate_zones(Instance &inst, draw::View &view)
{
  if (zones_evaluated_ || zones_.is_empty()) {
    return;
  }
  zones_evaluated_ = true;
  for (const ZoneTarget &zone : zones_) {
    for (int level = 1; level <= zone.levels; level++) {
      draw_instances(inst, view, zone.draw, level);
      /* End the rendering scope too. Vulkan groups consecutive vertex draws otherwise,
       * so a later draw can sample a field before its producing level is visible. */
      GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE | GPU_BARRIER_SHADER_IMAGE_ACCESS);
    }
    const bool capture = !zone.history_offsets.is_empty() && history_ && history_->needs_capture();
    if (std::getenv("BLENDER_VERTEX_FIELD_TRACE")) {
      fprintf(stderr, "Instance state: zone=%d count=%d levels=%d readbacks=%d bytes=%zu\n",
              zone.key.zone_id, zone.draw.count, zone.levels, int(capture),
              capture ? sizeof(float4) * zone.records : size_t(0));
    }
    if (!capture) {
      continue;
    }
    GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
    Vector<float4> values(zone.records);
    GPU_storagebuf_read(zone.draw.fields.state, values.data());
    for (const auto &state : GPU_material_frame_buffers(zone.draw.material)) {
      const int offset = zone.history_offsets[state.slot];
      if (offset < 0) {
        continue;
      }
      MaterialFrameBufferKey key = zone.key;
      key.buffer_name = state.name;
      key.buffer_type = int(state.type);
      MaterialFrameBufferSnapshot snapshot;
      snapshot.points = Vector<float4>(values.as_span().slice(offset, zone.draw.count));
      history_->stage(key, std::move(snapshot));
    }
    zones_captured_ = true;
  }
}

void MaterialFrameBuffer::draw_instances(Instance &inst, draw::View &view,
                                         const NormalTarget &target, const int level)
{
  gpu::Batch *batch = corner_point_batch(*target.geometry);
  draw::Batch points(batch, false);
  draw::PassSimple ps(level ? "Instance State" : "Instance Smooth Positions");
  ps.init();
  ps.state_set(DRW_STATE_NO_DRAW);
  ps.material_set(*inst.manager, target.material, false, inst.anisotropic_filtering);
  ps.bind_texture(RBUFS_UTILITY_TEX_SLOT, inst.pipelines.utility_tx);
  ps.bind_resources(inst.uniform_data);
  ps.bind_resources(inst.lights);
  ps.bind_resources(inst.shadows);
  ps.bind_resources(inst.volume.result);
  ps.bind_resources(inst.sampling);
  ps.bind_resources(inst.hiz_buffer.front);
  ps.bind_resources(inst.volume_probes);
  ps.bind_resources(inst.sphere_probes);
  ps.bind_resources(inst.planar_probes);
  const bool glossy = GPU_material_flag_get(target.material, GPU_MATFLAG_GLOSSY);
  if (glossy || GPU_material_flag_get(target.material, GPU_MATFLAG_TRANSPARENT)) {
    ps.bind_texture(HIZ_PREVIOUS_LAYER_TEX_SLOT, &inst.hiz_buffer.back.ref_tx_);
    ps.bind_texture(RADIANCE_PREVIOUS_LAYER_TEX_SLOT, &inst.render_buffers.combined_tx);
  }
  if (glossy) {
    ps.push_constant("use_blended_screen_reflection", false);
  }
  if (GPU_material_flag_get(target.material, GPU_MATFLAG_RAYCAST)) {
    ps.bind_texture(RAYCAST_DEPTH_TEX_SLOT, &inst.render_buffers.raycast_depth_tx);
    ps.bind_texture(OBJECT_ID_TEX_SLOT, &inst.render_buffers.object_id_tx);
    ps.bind_texture(PREPASS_NORMAL_TEX_SLOT, &inst.render_buffers.prepass_normal_tx);
  }
  if (target.fields.material) {
    ps.bind_ssbo("matbuf_read", target.fields.buffer ? target.fields.buffer : zero_vertices_);
    ps.push_constant("matbuf_config", target.fields.buffer ? target.fields.mapping : int2(0));
  }
  if (target.fields.state) {
    ps.bind_ssbo("instance_state", target.fields.state);
    ps.push_constant("instance_level", level);
  }
  if (target.positions) {
    ps.bind_ssbo("instance_fans", target.positions);
    ps.push_constant("fan_config", int2(target.corners, 0));
  }
  /* PassSimple reserves the first resource ID for the identity transform. */
  ps.push_constant("instance_output_first", 1);
  ps.draw(&points, target.count, target.corners, 0, target.handle);
  inst.manager->submit(ps, view);
  GPU_batch_discard(batch);
}

void MaterialFrameBuffer::evaluate_normals(Instance &inst, draw::View &view)
{
  evaluate_zones(inst, view);
  for (const NormalTarget &target : normal_targets_) {
    draw_instances(inst, view, target, 0);
  }
  if (!normal_targets_.is_empty()) {
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  }
}

void MaterialFrameBuffer::evaluate_level(Instance &inst, draw::View &view, Target &target,
                                         const int level)
{
  gpu::Batch *batch = corner_point_batch(*target.geometry, target.owners);
  draw::PassSimple evaluate_ps("Material Frame Buffer Vertices");
  evaluate_ps.init();
  evaluate_ps.state_set(DRW_STATE_NO_DRAW);
  evaluate_ps.material_set(*inst.manager, target.material, false, inst.anisotropic_filtering);
  inst.pipelines.bind_inactive_screen_buffers(evaluate_ps, target.material, true);
  /* Vulkan tracks the full material interface even with rasterization discarded. */
  inst.gbuffer.bind_optional_layers(evaluate_ps);
  evaluate_ps.bind_image(RBUFS_COLOR_SLOT, &inst.render_buffers.rp_color_tx);
  evaluate_ps.bind_image(RBUFS_VALUE_SLOT, &inst.render_buffers.rp_value_tx);
  evaluate_ps.bind_image(RBUFS_CRYPTOMATTE_SLOT, &inst.render_buffers.cryptomatte_tx);
  evaluate_ps.bind_resources(inst.uniform_data);
  evaluate_ps.bind_resources(inst.sampling);
  evaluate_ps.bind_resources(inst.velocity);
  evaluate_ps.bind_resources(inst.hiz_buffer.front);
  evaluate_ps.bind_resources(inst.cryptomatte);
  evaluate_ps.bind_texture(RBUFS_UTILITY_TEX_SLOT, inst.pipelines.utility_tx);
  const bool is_hybrid = GPU_material_flag_get(target.material, GPU_MATFLAG_SHADER_TO_RGBA) ||
                         GPU_material_flag_get(target.material, GPU_MATFLAG_LIGHTING);
  if (is_hybrid) {
    evaluate_ps.bind_resources(inst.lights);
    evaluate_ps.bind_resources(inst.shadows);
    evaluate_ps.bind_resources(inst.planar_probes);
    evaluate_ps.bind_texture(HIZ_PREVIOUS_LAYER_TEX_SLOT, &inst.hiz_buffer.back.ref_tx_);
    /* Only satisfy the discarded fragment interface; no fragment samples this texture. */
    evaluate_ps.bind_texture(RADIANCE_PREVIOUS_LAYER_TEX_SLOT, &inst.render_buffers.combined_tx);
  }
  if (is_hybrid || GPU_material_flag_get(target.material, GPU_MATFLAG_IBL)) {
    evaluate_ps.bind_resources(inst.sphere_probes);
    evaluate_ps.bind_resources(inst.volume_probes);
  }
  if (GPU_material_flag_get(target.material, GPU_MATFLAG_RAYCAST)) {
    /* Descriptor safety does not make screen-space raycasts vertex-domain evaluation. */
    evaluate_ps.bind_texture(RAYCAST_DEPTH_TEX_SLOT, &inst.render_buffers.raycast_depth_tx);
    evaluate_ps.bind_texture(OBJECT_ID_TEX_SLOT, &inst.render_buffers.object_id_tx);
    evaluate_ps.bind_texture(PREPASS_NORMAL_TEX_SLOT, &inst.render_buffers.prepass_normal_tx);
  }
  evaluate_ps.bind_ssbo("matbuf_read", target.vertex_data);
  evaluate_ps.bind_ssbo("matbuf_write", target.output);
  int2 config(target.corners_num, int(target.keys.size()));
  evaluate_ps.push_constant("matbuf_config", config);
  evaluate_ps.push_constant("matbuf_evaluate", level + 1);
  draw::Batch point_batch(batch, false);
  evaluate_ps.draw(&point_batch, 1, target.owners->index_len_get(), 0, target.handle);
  inst.manager->submit(evaluate_ps, view);
  GPU_batch_discard(batch);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);

  const Span<GPUVertexFieldUsage> usage = target.usage;
  gpu::Shader *shader = inst.shaders.static_shader_get(VERTEX_FIELD_PUBLISH);
  GPU_shader_bind(shader);
  GPU_storagebuf_bind(target.output, GPU_shader_get_ssbo_binding(shader, "points_buf"));
  GPU_storagebuf_bind(target.vertex_data, GPU_shader_get_ssbo_binding(shader, "published_buf"));
  GPU_storagebuf_bind(target.history_data, GPU_shader_get_ssbo_binding(shader, "history_buf"));
  GPU_storagebuf_bind(partial_, GPU_shader_get_ssbo_binding(shader, "partial_buf"));
  const int groups = std::min(max_partial_groups, (target.points_num - 1) / 128 + 1);
  for (const int64_t slot : target.keys.index_range()) {
    if (target.levels[slot] != level) {
      continue;
    }
    const int offset = int(slot) * target.points_num;
    const int2 history = target.history_offsets[slot];
    const int current = usage[slot].current_points ? target.current_base + offset : -1;
    const int stats = usage[slot].current_statistics ? target.statistics_base + int(slot) : -1;
    if (current < 0 && stats < 0 && history.x < 0 && history.y < 0) {
      continue;
    }
    const int points[3] = {target.points_num, offset, current};
    const int destinations[3] = {stats, history.x, history.y};
    GPU_shader_uniform_3iv(shader, "point_layout", points);
    GPU_shader_uniform_3iv(shader, "destinations", destinations);
    GPU_shader_uniform_1i(shader, "partial_count", 0);
    GPU_compute_dispatch(shader, groups, 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
    if (groups > 1 && (stats >= 0 || history.y >= 0)) {
      GPU_shader_uniform_1i(shader, "partial_count", groups);
      GPU_compute_dispatch(shader, 1, 1, 1);
      GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
    }
  }
  GPU_shader_unbind();
}

void MaterialFrameBuffer::capture_history(const Target &target)
{
  if (std::getenv("BLENDER_VERTEX_FIELD_TRACE")) {
    fprintf(stderr, "Vertex field: points=%d levels=%d readbacks=%d bytes=%zu\n",
            target.points_num, target.last_level + 1, int(target.history_size > 0),
            sizeof(float4) * target.history_size);
  }
  if (target.history_size == 0) {
    return;
  }
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<float4> values(target.history_size);
  GPU_storagebuf_read(target.history_data, values.data());
  for (const int64_t slot : target.keys.index_range()) {
    const int2 offsets = target.history_offsets[slot];
    if (offsets.x < 0 && offsets.y < 0) {
      continue;
    }
    MaterialFrameBufferSnapshot snapshot;
    if (offsets.x >= 0) {
      snapshot.points = Vector<float4>(values.as_span().slice(offsets.x, target.points_num));
    }
    if (offsets.y >= 0) {
      const float4 &record = values[offsets.y];
      snapshot.statistics = record.xyz();
      snapshot.valid_count = std::bit_cast<int>(record.w);
    }
    history_->stage(target.keys[slot], std::move(snapshot));
  }
}

void MaterialFrameBuffer::finish_frame(const bool canceled)
{
  if (!history_) {
    return;
  }
  if (canceled) {
    history_->discard();
  }
  else if (captured_ || zones_captured_) {
    history_->commit();
  }
}

}  // namespace blender::eevee
