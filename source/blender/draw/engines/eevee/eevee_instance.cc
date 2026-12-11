/* SPDX-FileCopyrightText: 2021 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 *
 * An instance contains all structures needed to do a complete render.
 */

#include <algorithm>
#include <bit>
#include <cmath>
#include <climits>
#include <cstdint>
#include <cstring>

#include "CLG_log.h"
#include "MEM_guardedalloc.h"

#include "BKE_camera.h"
#include "BKE_global.hh"
#include "BKE_object.hh"
#include "BKE_scene.hh"

#include "BLI_rect.hh"
#include "BLI_time.hh"
#include "BLI_timecode.hh"

#include "BLT_translation.hh"

#include "DEG_depsgraph_query.hh"

#include "DNA_camera_types.h"
#include "DNA_lightprobe_types.h"
#include "DNA_modifier_types.h"

#include "ED_screen.hh"
#include "ED_view3d.hh"
#include "GPU_capabilities.hh"
#include "GPU_context.hh"
#include "GPU_state.hh"
#include "GPU_pass.hh"
#include "GPU_work_in_flight.hh"
#include "IMB_imbuf_types.hh"

#include "RE_engine.h"
#include "RE_pipeline.h"

#include "eevee_instance.hh"

#include "DNA_particle_types.h"

#include "draw_context_private.hh"
#include "draw_debug.hh"
#include "draw_view_data.hh"

namespace blender::eevee {

CLG_LogRef Instance::log = {"eevee"};

MaterialFrameBuffer::~MaterialFrameBuffer()
{
  begin_sync();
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
  if (history_) {
    history_->begin_frame(frame);
  }
}

void MaterialFrameBuffer::begin_sync()
{
  for (gpu::StorageBuf *buffer : point_buffers_) {
    GPU_storagebuf_free(buffer);
  }
  point_buffers_.clear();
  targets_.clear();
}

bool MaterialFrameBuffer::has_history() const
{
  return history_ != nullptr;
}

void MaterialFrameBuffer::draw(draw::PassMain::Sub &pass,
                               GPUMaterial *material,
                               draw::Batch &geometry,
                               const draw::ResourceHandleRange handle,
                               const MaterialFrameBufferKey &key,
                               const int points_num,
                               const Span<int> corner_verts,
                               const Span<int> point_corners,
                               const int corners_num,
                               const Span<int2> adjacency,
                               const Span<int> neighbors)
{
  gpu::Shader *shader = GPU_material_get_shader(material);
  if (!shader || GPU_shader_get_uniform(shader, "matbuf_evaluate") == -1) {
    pass.draw(&geometry, handle);
    return;
  }
  if (!zero_points_) {
    const float4 zeros[3] = {};
    zero_points_ = GPU_storagebuf_create_ex(
        sizeof(float4), zeros, GPU_USAGE_STATIC, "EEVEE Empty State Output");
    zero_vertices_ = GPU_storagebuf_create_ex(
        sizeof(zeros), zeros, GPU_USAGE_STATIC, "EEVEE Empty State Input");
  }
  gpu::StorageBuf *input = zero_vertices_;
  const Span<const GPUFrameBufferState> states = GPU_material_frame_buffers(material);
  int2 config(0);
  const int64_t state_records = int64_t(points_num) * states.size();
  const int64_t meta_base = 3;
  const int64_t previous_base = meta_base + states.size();
  const int64_t corner_base = previous_base + state_records;
  const int64_t adjacency_base = corner_base + corners_num;
  const int64_t neighbor_base = adjacency_base + points_num;
  const int64_t statistics_base = neighbor_base + neighbors.size();
  const int64_t records_num = statistics_base + states.size();
  if (history_ && points_num > 0 && corners_num > 0 &&
      corner_verts.size() == corners_num && point_corners.size() == points_num &&
      adjacency.size() == points_num && records_num <= INT_MAX &&
      uint64_t(records_num) * sizeof(float4) <= GPU_max_storage_buffer_size() &&
      uint64_t(state_records) * sizeof(float4) <= GPU_max_storage_buffer_size())
  {
    const auto bits = [](int value) { return std::bit_cast<float>(uint32_t(value)); };
    const auto record = [&](int x, int y = 0, int z = 0, int w = 0) {
      return float4(bits(x), bits(y), bits(z), bits(w));
    };
    Vector<float4> packed(records_num, float4(0.0f));
    Vector<float4> values(std::max<int64_t>(1, state_records), float4(0.0f));
    Vector<MaterialFrameBufferKey> keys;
    Vector<bool> writable;
    bool has_writer = false;
    packed[0] = record(points_num, corners_num, int(states.size()), 1);
    packed[1] = record(int(meta_base), int(previous_base), int(corner_base), int(adjacency_base));
    packed[2] = record(int(neighbor_base), int(neighbors.size()), int(statistics_base));
    for (const GPUFrameBufferState &state : states) {
      MaterialFrameBufferKey state_key = key;
      state_key.buffer_name = state.name;
      state_key.buffer_type = int(state.type);
      keys.append(state_key);
      const bool can_write = state.valid && state.writers == 1;
      writable.append(can_write);
      has_writer |= can_write;
      packed[meta_base + state.slot] = record(int(state.type), state.writers, state.valid);
      if (state.valid) {
        const MaterialFrameBufferSnapshot *previous = history_->previous(state_key);
        if (previous && previous->points.size() == points_num) {
          values.as_mutable_span()
              .slice(int64_t(state.slot) * points_num, points_num)
              .copy_from(previous->points.as_span());
          packed[statistics_base + state.slot] = float4(previous->statistics,
                                                       bits(previous->valid_count));
        }
      }
    }
    if (state_records > 0) {
      packed.as_mutable_span().slice(previous_base, state_records).copy_from(values.as_span().take_front(state_records));
    }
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
    input = GPU_storagebuf_create_ex(
        packed.size() * sizeof(float4), packed.data(), GPU_USAGE_STATIC, "EEVEE Packed Previous States");
    point_buffers_.append(input);
    config = int2(corners_num, int(states.size()));
    if (!captured_ && has_writer && history_->needs_capture()) {
      gpu::StorageBuf *output = GPU_storagebuf_create_ex(
          values.size() * sizeof(float4), values.data(), GPU_USAGE_DYNAMIC, "EEVEE Packed Next States");
      point_buffers_.append(output);
      targets_.append({std::move(keys), std::move(writable), points_num, corners_num,
                       material, &geometry, handle, input, output});
    }
  }
  draw::PassMain::Sub &object_pass = pass.sub("MaterialFrameBuffer");
  object_pass.bind_ssbo("matbuf_read", input);
  object_pass.bind_ssbo("matbuf_write", zero_points_);
  object_pass.push_constant("matbuf_config", config);
  object_pass.push_constant("matbuf_evaluate", 0);
  object_pass.draw(&geometry, handle);
}

void MaterialFrameBuffer::evaluate(Instance &inst, draw::View &view)
{
  if (captured_ || targets_.is_empty() || !history_ || !history_->needs_capture()) {
    return;
  }
  for (const Target &target : targets_) {
    /* VBOs are populated after sync. Borrow them only now, without the triangle index buffer. */
    gpu::Batch *source = target.geometry->gpu_batch();
    gpu::Batch *batch = GPU_batch_create(GPU_PRIM_POINTS, source->verts[0], nullptr);
    for (int i = 1; i < GPU_BATCH_VBO_MAX_LEN; i++) {
      if (source->verts[i]) {
        GPU_batch_vertbuf_add(batch, source->verts[i], false);
      }
    }
    draw::PassSimple evaluate_ps("Material Frame Buffer Vertices");
    evaluate_ps.init();
    evaluate_ps.state_set(DRW_STATE_NO_DRAW);
    evaluate_ps.material_set(*inst.manager, target.material, false, inst.anisotropic_filtering);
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
    evaluate_ps.push_constant("matbuf_evaluate", 1);
    draw::Batch point_batch(batch, false);
    evaluate_ps.draw(&point_batch, 1, target.corners_num, 0, target.handle);
    inst.manager->submit(evaluate_ps, view);
    GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
    Vector<float4> values(int64_t(target.points_num) * target.keys.size());
    GPU_storagebuf_read(target.output, values.data());
    for (const int64_t slot : target.keys.index_range()) {
      if (!target.writable[slot]) {
        continue;
      }
      Vector<float4> state_values(values.as_span().slice(slot * target.points_num, target.points_num));
      for (float4 &value : state_values) {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z)) {
          value = float4(0.0f);
        }
      }
      history_->stage(target.keys[slot], std::move(state_values));
    }
    GPU_batch_discard(batch);
  }
  captured_ = true;
}

void MaterialFrameBuffer::finish_frame(const bool canceled)
{
  if (!history_) {
    return;
  }
  if (canceled) {
    history_->discard();
  }
  else if (captured_) {
    history_->commit();
  }
}

void *Instance::debug_scope_render_frame = nullptr;
void *Instance::debug_scope_render_sample = nullptr;
void *Instance::debug_scope_irradiance_setup = nullptr;
void *Instance::debug_scope_irradiance_sample = nullptr;

/* -------------------------------------------------------------------- */
/** \name Initialization
 *
 * Initialization functions need to be called once at the start of a frame.
 * Active camera, render extent and enabled render passes are immutable until next init.
 * This takes care of resizing output buffers and view in case a parameter changed.
 * IMPORTANT: xxx.init() functions are NOT meant to acquire and allocate DRW resources.
 * Any attempt to do so will likely produce use after free situations.
 * \{ */

void Instance::init()
{
  this->draw_ctx = DRW_context_get();

  Depsgraph *depsgraph = draw_ctx->depsgraph;
  Scene *scene = draw_ctx->scene;
  View3D *v3d = draw_ctx->v3d;
  ARegion *region = draw_ctx->region;
  RegionView3D *rv3d = draw_ctx->rv3d;

  DefaultTextureList *dtxl = draw_ctx->viewport_texture_list_get();
  int2 size = int2(GPU_texture_width(dtxl->color), GPU_texture_height(dtxl->color));

  draw::View &default_view = draw::View::default_get();

  Object *camera = nullptr;
  /* Get render borders. */
  rcti rect;
  BLI_rcti_init(&rect, 0, size[0], 0, size[1]);
  rcti visible_rect = rect;
  if (v3d) {
    if (rv3d && (rv3d->persp == RV3D_CAMOB)) {
      camera = v3d->camera;
    }
    /* Panoramic camera need the full film, none of the border resize below apply.
     * TODO: passepartout crop is unsupported for panoramic camera.
     * Could reuse the uv_scale/uv_bias remap already used for camera shift (see Camera::sync). */
    const bool is_panoramic_camera =
        camera && camera->type == OB_CAMERA &&
        reinterpret_cast<const blender::Camera *>(camera->data)->type == CAM_PANO;

    if (draw_ctx->is_viewport_image_render() || draw_ctx->is_viewport_xr()) {
      if (camera) {
        if (!is_panoramic_camera && (scene->r.mode & R_BORDER)) {
          rect.xmin = scene->r.border.xmin * size[0];
          rect.ymin = scene->r.border.ymin * size[1];
          rect.xmax = scene->r.border.xmax * size[0];
          rect.ymax = scene->r.border.ymax * size[1];
        }
      }
      else if (v3d->flag2 & V3D_RENDER_BORDER) {
        rect.xmin = v3d->render_border.xmin * size[0];
        rect.ymin = v3d->render_border.ymin * size[1];
        rect.xmax = v3d->render_border.xmax * size[0];
        rect.ymax = v3d->render_border.ymax * size[1];
      }
    }
    else {
      rctf border;
      if (rv3d && !is_panoramic_camera &&
          BKE_camera_view_render_border(
              scene, depsgraph, v3d, rv3d, size[0], size[1], &border, nullptr))
      {
        BLI_rcti_rctf_copy_floor(&rect, &border);
      }
    }
    /* Clamp it to the viewport area. */
    rect.xmin = max(rect.xmin, 0);
    rect.ymin = max(rect.ymin, 0);
    rect.xmax = min(rect.xmax, size.x);
    rect.ymax = min(rect.ymax, size.y);

    if (draw_ctx->is_viewport_image_render() || draw_ctx->is_viewport_xr()) {
      const float2 vp_size = draw_ctx->viewport_size_get();
      visible_rect.xmax = vp_size[0];
      visible_rect.ymax = vp_size[1];
      visible_rect.xmin = visible_rect.ymin = 0;
    }
    else {
      visible_rect = *ED_region_visible_rect(region);
    }
  }

  init(size, &rect, &visible_rect, nullptr, depsgraph, camera, nullptr, &default_view, v3d, rv3d);
}

void Instance::init(const int2 &output_res,
                    const rcti *output_rect,
                    const rcti *visible_rect,
                    RenderEngine *render_,
                    Depsgraph *depsgraph_,
                    Object *camera_object_,
                    const RenderLayer *render_layer_,
                    View *drw_view_,
                    const View3D *v3d_,
                    const RegionView3D *rv3d_)
{
  this->draw_ctx = DRW_context_get();

  render = render_;
  depsgraph = depsgraph_;
  camera_orig_object = camera_object_;
  render_layer = render_layer_;
  drw_view = drw_view_;
  v3d = v3d_;
  rv3d = rv3d_;
  manager = DRW_manager_get();
  update_eval_members();
  if (is_viewport()) {
    material_frame_buffer.set_history(draw_ctx->is_viewport_image_render() ||
                                              draw_ctx->is_viewport_xr() ?
                                          nullptr :
                                          &viewport_material_frame_history);
  }
  material_frame_buffer.begin_frame(scene->r.cfra);

  info_ = "";

  if (is_viewport()) {
    is_image_render = draw_ctx->is_image_render();
    is_viewport_image_render = draw_ctx->is_viewport_image_render();
    is_playback = draw_ctx->is_playback();
    is_navigating = draw_ctx->is_navigating();
    is_painting = draw_ctx->is_painting();
    is_transforming = draw_ctx->is_transforming();
    draw_overlays = v3d && (v3d->flag2 & V3D_HIDE_OVERLAYS) == 0;

    /* Note: Do not update the value here as we use it during sync for checking ID updates. */
    if (depsgraph_last_update_ != DEG_get_update_count(depsgraph)) {
      sampling.reset();
    }
    if (assign_if_different(is_viewport_compositor_used, draw_ctx->is_viewport_compositor_used()))
    {
      sampling.reset();
    }
    if (assign_if_different(debug_mode, eDebugMode(G.debug_value))) {
      sampling.reset();
    }
    if (output_res != film.display_extent_get()) {
      sampling.reset();
    }
    if (output_rect) {
      int2 offset = int2(output_rect->xmin, output_rect->ymin);
      int2 extent = int2(BLI_rcti_size_x(output_rect), BLI_rcti_size_y(output_rect));
      if (offset != film.get_data().offset || extent != film.get_data().extent) {
        sampling.reset();
      }
    }
    if (assign_if_different(overlays_enabled_, v3d && !(v3d->flag2 & V3D_HIDE_OVERLAYS))) {
      sampling.reset();
    }
    if (is_painting) {
      sampling.reset();
    }
    if (is_navigating && scene->eevee.flag & SCE_EEVEE_SHADOW_JITTERED_VIEWPORT) {
      sampling.reset();
    }
    if (is_playback) {
      sampling.reset();
    }
  }
  else {
    is_image_render = true;
  }

  rcti lookdev_rect = *visible_rect;
  if (is_viewport() && v3d && rv3d && rv3d->persp == RV3D_CAMOB && v3d->camera &&
      !draw_ctx->is_viewport_image_render() && !draw_ctx->is_viewport_xr())
  {
    /* Anchor reference spheres to camera border. */
    const rctf camera_border = BKE_camera_view_border(scene,
                                                      depsgraph,
                                                      v3d,
                                                      rv3d,
                                                      draw_ctx->region->winx,
                                                      draw_ctx->region->winy,
                                                      false,
                                                      false,
                                                      false);
    BLI_rcti_rctf_copy(&lookdev_rect, &camera_border);
  }

  anisotropic_filtering = GPU_anisotropic_filtering_flags(scene->r.anisotropic_filter);

  sampling.init(scene);
  camera.init();
  film.init(output_res, output_rect);
  const int transparency_noise = scene->eevee.transparency_dither_noise;
  if (is_viewport() && pipelines.data.transparency_noise != transparency_noise) {
    sampling.reset();
    film.reset_transparency_noise_history();
    transparency_noise_viewport_phase_ = 0;
  }
  pipelines.data.transparency_noise = transparency_noise;
  transparency_noise_frame_ = uint(scene->r.cfra);
  render_buffers.init();
  ambient_occlusion.init();
  velocity.init();
  raytracing.init();
  depth_of_field.init();
  shadows.init();
  motion_blur.init();
  main_view.init();
  light_probes.init();
  planar_probes.init();
  /* Irradiance Cache needs reflection probes to be initialized. */
  sphere_probes.init();
  volume_probes.init();
  volume.init();
  lookdev.init(&lookdev_rect);

  /* Request static shaders */
  ShaderGroups shader_request = DEFERRED_LIGHTING_SHADERS | SHADOW_SHADERS | FILM_SHADERS |
                                HIZ_SHADERS | SPHERE_PROBE_SHADERS | VOLUME_PROBE_SHADERS |
                                LIGHT_CULLING_SHADERS;
  SET_FLAG_FROM_TEST(shader_request, depth_of_field.enabled(), DEPTH_OF_FIELD_SHADERS);
  SET_FLAG_FROM_TEST(shader_request, needs_planar_probe_passes(), DEFERRED_PLANAR_SHADERS);
  SET_FLAG_FROM_TEST(shader_request, needs_lightprobe_sphere_passes(), DEFERRED_CAPTURE_SHADERS);
  SET_FLAG_FROM_TEST(shader_request, motion_blur.postfx_enabled(), MOTION_BLUR_SHADERS);
  SET_FLAG_FROM_TEST(shader_request, raytracing.use_fast_gi(), FAST_GI_SHADERS);
  SET_FLAG_FROM_TEST(shader_request, raytracing.use_raytracing(), RAYTRACING_SHADERS);

  loaded_shaders = ShaderGroups::NONE;
  loaded_shaders |= shaders.static_shaders_load_async(shader_request);
  loaded_shaders |= materials.default_materials_load_async();

  if (is_image_render) {
    /* Ensure all deferred shaders have been compiled to kick-start asynchronous specialization. */
    loaded_shaders |= shaders.static_shaders_wait_ready(DEFERRED_LIGHTING_SHADERS);
  }

  if (loaded_shaders & DEFERRED_LIGHTING_SHADERS) {
    bool ready = shaders.request_specializations(
        is_image_render,
        render_buffers.data.shadow_id,
        shadows.get_data().ray_count,
        shadows.get_data().step_count,
        DeferredLayer::do_split_direct_indirect_radiance(*this),
        DeferredLayer::do_merge_direct_indirect_eval(*this));
    SET_FLAG_FROM_TEST(loaded_shaders, ready, DEFERRED_LIGHTING_SHADERS);
  }

  if (is_image_render) {
    loaded_shaders |= shaders.static_shaders_wait_ready(shader_request);
    loaded_shaders |= materials.default_materials_wait_ready();
  }

  /* Needed bits to be able to display something to the screen. */
  needed_shaders = shader_request | DEFAULT_MATERIALS;

  skip_render_ = !is_loaded(needed_shaders) || !film.is_valid_render_extent();

  if (!samples_in_flight) {
    /** Allow up to 3 samples in flight on the GPU. */
    samples_in_flight = gpu::WorkInFlight::create(3);
  }
}

void Instance::init_light_bake(Depsgraph *depsgraph, draw::Manager *manager)
{
  this->depsgraph = depsgraph;
  this->manager = manager;
  camera_orig_object = nullptr;
  render = nullptr;
  render_layer = nullptr;
  drw_view = nullptr;
  v3d = nullptr;
  rv3d = nullptr;
  update_eval_members();

  is_light_bake = true;
  debug_mode = eDebugMode(G.debug_value);
  info_ = "";

  sampling.init(scene);
  camera.init();
  /* Film isn't used but init to avoid side effects in other module. */
  rcti empty_rect{0, 0, 0, 0};
  film.init(int2(1), &empty_rect);
  render_buffers.init();
  ambient_occlusion.init();
  velocity.init();
  raytracing.init();
  depth_of_field.init();
  shadows.init();
  motion_blur.init();
  main_view.init();
  light_probes.init();
  planar_probes.init();
  /* Irradiance Cache needs reflection probes to be initialized. */
  sphere_probes.init();
  volume_probes.init();
  volume.init();
  lookdev.init(&empty_rect);

  needed_shaders = IRRADIANCE_BAKE_SHADERS | SHADOW_SHADERS | SURFEL_SHADERS;
  shaders.static_shaders_load_async(needed_shaders);
  shaders.static_shaders_wait_ready(needed_shaders);
}

void Instance::set_time(float time)
{
  BLI_assert(render);
  DRW_render_set_time(render, depsgraph, floorf(time), fractf(time));
  update_eval_members();
}

void Instance::update_eval_members()
{
  scene = DEG_get_evaluated_scene(depsgraph);
  view_layer = DEG_get_evaluated_view_layer(depsgraph);
  camera_eval_object = (camera_orig_object) ? DEG_get_evaluated(depsgraph, camera_orig_object) :
                                              nullptr;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Sync
 *
 * Sync will gather data from the scene that can change over a time step (i.e: motion steps).
 * IMPORTANT: xxx.sync() functions area responsible for creating DRW resources as
 * well as querying temp texture pool. All DRWPasses should be ready by the end end_sync().
 * \{ */

void Instance::begin_sync()
{
  /* Needs to be first for sun light parameters.
   * Also not skipped to be able to request world shader.
   * If engine shaders are not ready, will skip the pipeline sync. */
  world.sync();

  if (skip_render_) {
    return;
  }

  material_frame_buffer.begin_sync();
  materials.begin_sync();
  velocity.begin_sync(); /* NOTE: Also syncs camera. */
  lights.begin_sync();
  shadows.begin_sync();
  volume.begin_sync();
  pipelines.begin_sync();
  cryptomatte.begin_sync();
  sphere_probes.begin_sync();
  light_probes.begin_sync();

  depth_of_field.sync();
  raytracing.sync();
  motion_blur.sync();
  hiz_buffer.sync();
  main_view.sync();
  film.sync();
  ambient_occlusion.sync();
  volume_probes.sync();
  lookdev.sync();

  use_surfaces = (view_layer->layflag & SCE_LAY_SOLID) != 0;
  use_curves = (view_layer->layflag & SCE_LAY_STRAND) != 0;
  use_volumes = (view_layer->layflag & SCE_LAY_VOLUMES) != 0;

  if (is_light_bake) {
    /* Do not use render layer visibility during bake.
     * NOTE: This is arbitrary and could be changed if needed. */
    use_surfaces = use_curves = use_volumes = true;
  }

  if (is_viewport() && velocity.camera_has_motion()) {
    sampling.reset();
  }
}

void Instance::object_sync(ObjectRef &ob_ref, Manager & /*manager*/)
{
  if (skip_render_) {
    return;
  }

  Object *ob = ob_ref.object;
  const bool is_renderable_type = ELEM(ob->type,
                                       OB_CURVES,
                                       OB_GREASE_PENCIL,
                                       OB_MESH,
                                       OB_POINTCLOUD,
                                       OB_VOLUME,
                                       OB_LAMP,
                                       OB_LIGHTPROBE);
  const int ob_visibility = DRW_object_visibility_in_active_context(ob);
  const bool partsys_is_visible = (ob_visibility & OB_VISIBLE_PARTICLES) != 0 &&
                                  (ob->type == OB_MESH);
  const bool object_is_visible = DRW_object_is_renderable(ob) &&
                                 (ob_visibility & OB_VISIBLE_SELF) != 0;

  if (!is_renderable_type || (!partsys_is_visible && !object_is_visible)) {
    return;
  }

  if (partsys_is_visible && ob != draw_ctx->object_edit) {
    auto sync_hair = [&](const HairParticleInfo &info) { sync.sync_curves(ob_ref, &info); };
    foreach_hair_particle(*this, ob_ref, sync_hair);
  }

  if (object_is_visible) {
    switch (ob->type) {
      case OB_LAMP:
        lights.sync_light(ob_ref);
        break;
      case OB_MESH:
        if (!sync.sync_sculpt(ob_ref)) {
          sync.sync_mesh(ob_ref);
        }
        break;
      case OB_POINTCLOUD:
        sync.sync_pointcloud(ob_ref);
        break;
      case OB_VOLUME:
        sync.sync_volume(ob_ref);
        break;
      case OB_CURVES:
        sync.sync_curves(ob_ref);
        break;
      case OB_LIGHTPROBE:
        light_probes.sync_probe(ob_ref);
        break;
      default:
        break;
    }
  }
}

void Instance::end_sync()
{
  if (skip_render_) {
    /* We might run in the case where the next check sets skip_render_ to false after the
     * begin_sync was skipped, which would call `end_sync` function with invalid data. */
    return;
  }

  bool use_sss = pipelines.deferred.closure_bits_get() & CLOSURE_SSS;
  bool use_volume = volume.will_enable();

  ShaderGroups request_bits = NONE;
  SET_FLAG_FROM_TEST(request_bits, use_sss, SUBSURFACE_SHADERS);
  SET_FLAG_FROM_TEST(request_bits, use_volume, VOLUME_EVAL_SHADERS);
  loaded_shaders |= shaders.static_shaders_load_async(request_bits);
  needed_shaders |= request_bits;

  if (is_image_render) {
    loaded_shaders |= shaders.static_shaders_wait_ready(request_bits);
  }

  /* Reset temporal accumulation if new textures will be loaded this frame to avoid ghosting. */
  if (is_viewport() && manager->has_deferred_textures()) {
    sampling.reset();
  }

  velocity.end_sync();
  volume.end_sync();  /* Needs to be before shadows. */
  shadows.end_sync(); /* Needs to be before lights. */
  lights.end_sync();
  sampling.end_sync();
  subsurface.end_sync();
  film.end_sync();
  cryptomatte.end_sync();
  pipelines.end_sync();
  light_probes.end_sync();
  sphere_probes.end_sync();
  planar_probes.end_sync();

  depsgraph_last_update_ = DEG_get_update_count(depsgraph);
}

void Instance::render_sync()
{
  manager->begin_sync();

  begin_sync();

  DRW_render_object_iter(
      render, depsgraph, [this](draw::ObjectRef &ob_ref, RenderEngine *, Depsgraph *) {
        this->object_sync(ob_ref, *this->manager);
      });

  velocity.geometry_steps_fill();

  end_sync();

  manager->end_sync();
}

bool Instance::needs_lightprobe_sphere_passes() const
{
  return sphere_probes.update_probes_this_sample_;
}

bool Instance::do_lightprobe_sphere_sync() const
{
  return (materials.queued_shaders_count == 0) && (materials.queued_textures_count == 0) &&
         needs_lightprobe_sphere_passes();
}

bool Instance::needs_planar_probe_passes() const
{
  return planar_probes.update_probes_;
}

bool Instance::do_planar_probe_sync() const
{
  return (materials.queued_shaders_count == 0) && (materials.queued_textures_count == 0) &&
         needs_planar_probe_passes();
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Rendering
 * \{ */

void Instance::render_sample()
{
  if (sampling.finished_viewport()) {
    DRW_submission_start();
    uniform_data.push_update();
    film.display();
    lookdev.display();
    DRW_submission_end();
    return;
  }

  /* Motion blur may need to do re-sync after a certain number of sample. */
  if (!is_viewport() && sampling.do_render_sync()) {
    render_sync();
    while (materials.queued_shaders_count > 0 || materials.queued_textures_count > 0) {
      GPU_pass_cache_wait_for_all();
      /** WORKAROUND: Re-sync now that all shaders are compiled. */
      /* This may need to happen more than once, since actual materials may require more passes
       * (eg. volume ones) than the fallback material used for queued passes. */
      /* TODO(@pragma37): There seems to be an issue where multiple `step_object_sync` calls on the
       * same step can cause mismatching `has_motion` values between sync. */
      render_sync();
    }
  }

  DebugScope debug_scope(debug_scope_render_sample, "EEVEE.render_sample");

  {
    /* Critical section. Potential gpu::Shader concurrent usage. */
    DRW_submission_start();

    if (pipelines.data.transparency_noise == SCE_EEVEE_TRANSPARENCY_STBN) {
      const uint phase = is_viewport() ? transparency_noise_viewport_phase_++ :
                                        transparency_noise_frame_ + uint(sampling.sample_index());
      pipelines.data.transparency_noise_phase = phase;
      CLOG_DEBUG(&Instance::log,
                 "Transparency STBN %s phase %u",
                 is_viewport() ? "viewport" : "render",
                 phase % UTIL_TRANSPARENCY_STBN_DEPTH);
    }
    sampling.step();
    film.update_sample_table();
    uniform_data.push_update();

    capture_view.render_world();
    lookdev.rotate_world();
    capture_view.render_probes();

    main_view.render();

    lookdev_view.render();

    DRW_submission_end();
  }
  motion_blur.step();
}

void Instance::render_read_result(RenderEngine *engine,
                                  RenderLayer *render_layer,
                                  const char *view_name)
{
  eViewLayerEEVEEPassType pass_bits = film.enabled_passes_get();

  for (auto i : IndexRange(EEVEE_RENDER_PASS_MAX_BIT + 1)) {
    eViewLayerEEVEEPassType pass_type = eViewLayerEEVEEPassType(pass_bits & (1 << i));
    if (pass_type == 0) {
      continue;
    }

    Vector<std::string> pass_names = Film::pass_to_render_pass_names(pass_type, view_layer);
    for (int64_t pass_offset : IndexRange(pass_names.size())) {
      RenderPass *rp = RE_pass_find_by_name(
          render_layer, pass_names[pass_offset].c_str(), view_name);
      if (!rp) {
        continue;
      }
      float *result = film.read_pass(pass_type, pass_offset);

      if (result) {
        RE_AcquireResultWrite(engine->re);
        /* WORKAROUND: We use texture read to avoid using a frame-buffer to get the render result.
         * However, on some implementation, we need a buffer with a few extra bytes for the read to
         * happen correctly (see #GLTexture::read()). So we need a custom memory allocation. */
        /* Avoid `memcpy()`, replace the pointer directly. */
        RE_pass_set_buffer_data(rp, result);
        RE_ReleaseResult(engine->re);
      }
    }
  }

  /* AOVs. */
  for (ViewLayerAOV &aov : view_layer->aovs) {
    if ((aov.flag & AOV_CONFLICT) != 0) {
      continue;
    }
    RenderPass *rp = RE_pass_find_by_name(render_layer, aov.name, view_name);
    if (!rp) {
      continue;
    }
    float *result = film.read_aov(&aov);

    if (result) {
      RE_AcquireResultWrite(engine->re);
      /* WORKAROUND: We use texture read to avoid using a frame-buffer to get the render result.
       * However, on some implementation, we need a buffer with a few extra bytes for the read to
       * happen correctly (see #GLTexture::read()). So we need a custom memory allocation. */
      /* Avoid #memcpy(), replace the pointer directly. */
      RE_pass_set_buffer_data(rp, result);
      RE_ReleaseResult(engine->re);
    }
  }

  /* The vector pass is initialized to weird values. Set it to neutral value if not rendered. */
  if ((pass_bits & EEVEE_RENDER_PASS_VECTOR) == 0) {
    for (const std::string &vector_pass_name :
         Film::pass_to_render_pass_names(EEVEE_RENDER_PASS_VECTOR, view_layer))
    {
      RenderPass *vector_rp = RE_pass_find_by_name(
          render_layer, vector_pass_name.c_str(), view_name);
      if (vector_rp) {
        memset(vector_rp->ibuf->float_data_for_write(),
               0,
               sizeof(float) * 4 * vector_rp->rectx * vector_rp->recty);
      }
    }
  }
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Interface
 * \{ */

void Instance::render_frame(RenderEngine *engine, RenderLayer *render_layer, const char *view_name)
{
  skip_render_ = skip_render_ || !is_loaded(needed_shaders);

  if (skip_render_) {
    if (!info_.empty()) {
      RE_engine_set_error_message(engine, info_.c_str());
      info_ = "";
    }
    return;
  }

  DebugScope debug_scope(debug_scope_render_frame, "EEVEE.render_frame");

  /* TODO: Break on RE_engine_test_break(engine) */
  double start_time = BLI_time_now_seconds();
  while (!sampling.finished()) {
    samples_in_flight->begin_work();
    this->render_sample();

    if ((sampling.sample_index() == 1) || ((sampling.sample_index() % 25) == 0) ||
        sampling.finished())
    {
      /* TODO: Use `fmt`. */
      std::string re_info = "Rendering " + std::to_string(sampling.sample_index()) + " / " +
                            std::to_string(sampling.sample_count()) + " samples";
      RE_engine_update_stats(engine, nullptr, re_info.c_str());
    }

    samples_in_flight->end_work();
    GPU_render_step();
    sampling.update_time();

#if 0
    /* TODO(fclem) print progression. */
    RE_engine_update_progress(engine, float(sampling.sample_index()) / float(sampling.sample_count()));
    /* TODO(fclem): Does not currently work. But would be better to just display to 2D view like
     * cycles does. */
    if (G.background == false && first_read) {
      /* Allow to preview the first sample. */
      /* TODO(fclem): Might want to not do this during animation render to avoid too much stall. */
      this->render_read_result(render_layer, view_name);
      first_read = false;
      DRW_render_context_disable(render->re);
      /* Allow the 2D viewport to grab the ticket mutex to display the render. */
      DRW_render_context_enable(render->re);
    }
#endif
  }

  DRW_submission_start();
  this->film.dlss_finish();
  DRW_submission_end();

  this->film.cryptomatte_sort();

  this->render_read_result(engine, render_layer, view_name);
  material_frame_buffer.finish_frame(RE_engine_test_break(engine));

  if (!is_viewport()) {
    double time_elapsed = BLI_time_now_seconds() - start_time;
    std::string message = fmt::format(
        "Rendered {} samples in {:.6f} seconds", sampling.sample_index(), time_elapsed);
    CLOG_INFO(&Instance::log, "%s", message.c_str());
  }

  if (!info_.empty()) {
    RE_engine_set_error_message(
        engine, RPT_("Errors during render. See the System Console for more info."));
    printf("%s", info_.c_str());
    info_ = "";
  }
}

void Instance::draw_viewport()
{
  if (skip_render_ || !is_loaded(needed_shaders)) {
    DefaultFramebufferList *dfbl = draw_ctx->viewport_framebuffer_list_get();
    GPU_framebuffer_clear_color_depth(dfbl->default_fb, double4(0.0), 1.0f);
    if (!is_loaded(needed_shaders & ~WORLD_SHADERS)) {
      info_append_i18n("Compiling EEVEE engine shaders");
      DRW_viewport_request_redraw();
    }
    /* Do not swap if the velocity module didn't go through a full sync cycle. */
    if (!is_loaded(needed_shaders)) {
      /* The velocity module can reference some gpu::Batch. Calling this function
       * make sure we release these references and don't de-reference them later as
       * they might have been freed. */
      velocity.step_swap();
    }
    return;
  }

  render_sample();
  material_frame_buffer.finish_frame(false);
  velocity.step_swap();

  if (is_viewport_compositor_used) {
    this->film.write_viewport_compositor_passes();
  }

  /* Do not request redraw during viewport animation to lock the frame-rate to the animation
   * playback rate. This is in order to preserve motion blur aspect and also to avoid TAA reset
   * that can show flickering. */
  if (!sampling.finished_viewport() && !is_playback) {
    DRW_viewport_request_redraw();
  }

  if (materials.queued_shaders_count > 0 || materials.queued_textures_count > 0) {
    if (materials.queued_textures_count > 0) {
      info_append_i18n("Loading textures ({} remaining)", materials.queued_textures_count);
    }
    if (materials.queued_shaders_count > 0) {
      info_append_i18n("Compiling shaders ({} remaining)", materials.queued_shaders_count);
      if (GPU_backend_get_type() == GPU_BACKEND_OPENGL && !GPU_use_subprocess_compilation() &&
          /* Only recommend subprocesses when there is known gain. */
          (GPU_type_matches(GPU_DEVICE_NVIDIA, GPU_OS_ANY, GPU_DRIVER_ANY) ||
           GPU_type_matches(GPU_DEVICE_INTEL, GPU_OS_WIN, GPU_DRIVER_ANY) ||
           GPU_type_matches(GPU_DEVICE_ATI, GPU_OS_ANY, GPU_DRIVER_OFFICIAL)))
      {
        info_append_i18n(
            "Setting Preferences > System > Shader Compilation Method to Subprocess might improve "
            "compilation time.");
      }
    }
    DRW_viewport_request_redraw();
  }
  else if (materials.queued_optimize_shaders_count > 0) {
    info_append_i18n("Optimizing shaders ({} remaining)", materials.queued_optimize_shaders_count);
  }
}

void Instance::draw_viewport_image_render()
{
  if (skip_render_) {
    return;
  }

  do {
    /* Render at least once to blit the finished image. */
    samples_in_flight->begin_work();
    this->render_sample();
    samples_in_flight->end_work();
    sampling.update_time();
  } while (!sampling.finished_viewport());
  velocity.step_swap();

  if (is_viewport_compositor_used) {
    this->film.write_viewport_compositor_passes();
  }
}

void Instance::draw(Manager & /*manager*/)
{
  if (is_viewport_image_render) {
    draw_viewport_image_render();
  }
  else {
    draw_viewport();
  }
  STRNCPY(info, info_get());
  DefaultFramebufferList *dfbl = draw_ctx->viewport_framebuffer_list_get();
  GPU_framebuffer_viewport_reset(dfbl->default_fb);
}

void Instance::store_metadata(RenderResult *render_result)
{
  if (skip_render_) {
    return;
  }
  cryptomatte.store_metadata(render_result);
}

void Instance::update_passes(RenderEngine *engine, Scene *scene, ViewLayer *view_layer)
{
  RE_engine_register_pass(engine, scene, view_layer, RE_PASSNAME_COMBINED, 4, "RGBA", SOCK_RGBA);

#define CHECK_PASS_LEGACY(name, type, channels, chanid) \
  if (view_layer->passflag & (SCE_PASS_##name)) { \
    RE_engine_register_pass( \
        engine, scene, view_layer, RE_PASSNAME_##name, channels, chanid, type); \
  } \
  ((void)0)
#define CHECK_PASS_EEVEE(name, type, channels, chanid) \
  if (view_layer->eevee.render_passes & (EEVEE_RENDER_PASS_##name)) { \
    RE_engine_register_pass( \
        engine, scene, view_layer, RE_PASSNAME_##name, channels, chanid, type); \
  } \
  ((void)0)
#define CHECK_PASS_DENOISING(name, type, channels, chanid) \
  if (view_layer->eevee.denoising_pass_flags & (EEVEE_DENOISING_PASS_STORE)) { \
    RE_engine_register_pass( \
        engine, scene, view_layer, RE_PASSNAME_##name, channels, chanid, type); \
  } \
  ((void)0)

  CHECK_PASS_LEGACY(DEPTH, SOCK_FLOAT, 1, "Z");
  CHECK_PASS_LEGACY(MIST, SOCK_FLOAT, 1, "Z");
  CHECK_PASS_LEGACY(NORMAL, SOCK_VECTOR, 3, "XYZ");
  CHECK_PASS_LEGACY(POSITION, SOCK_VECTOR, 3, "XYZ");
  CHECK_PASS_LEGACY(VECTOR, SOCK_VECTOR, 4, "XYZW");
  CHECK_PASS_LEGACY(DIFFUSE_DIRECT, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(DIFFUSE_COLOR, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(GLOSSY_DIRECT, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(GLOSSY_COLOR, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_EEVEE(VOLUME_LIGHT, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(EMIT, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(ENVIRONMENT, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(SHADOW, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_LEGACY(AO, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_EEVEE(TRANSPARENT, SOCK_RGBA, 4, "RGBA");
  CHECK_PASS_DENOISING(DENOISING_DEPTH, SOCK_FLOAT, 1, "X");
  CHECK_PASS_DENOISING(DENOISING_NORMAL, SOCK_VECTOR, 3, "XYZ");
  CHECK_PASS_DENOISING(DENOISING_ROUGHNESS, SOCK_FLOAT, 1, "X");
  CHECK_PASS_DENOISING(DENOISING_DIFFUSE_ALBEDO, SOCK_RGBA, 3, "RGB");
  CHECK_PASS_DENOISING(DENOISING_SPECULAR_ALBEDO, SOCK_RGBA, 3, "RGB");

  for (ViewLayerAOV &aov : view_layer->aovs) {
    if ((aov.flag & AOV_CONFLICT) != 0) {
      continue;
    }
    switch (aov.type) {
      case AOV_TYPE_COLOR:
        RE_engine_register_pass(engine, scene, view_layer, aov.name, 4, "RGBA", SOCK_RGBA);
        break;
      case AOV_TYPE_VALUE:
        RE_engine_register_pass(engine, scene, view_layer, aov.name, 1, "X", SOCK_FLOAT);
        break;
      default:
        break;
    }
  }

  /* NOTE: Name channels lowercase `rgba` so that compression rules check in OpenEXR DWA code uses
   * lossless compression. Reportedly this naming is the only one which works good from the
   * interoperability point of view. Using `xyzw` naming is not portable. */
  auto register_cryptomatte_passes = [&](eViewLayerCryptomatteFlags cryptomatte_layer,
                                         eViewLayerEEVEEPassType eevee_pass) {
    if (view_layer->cryptomatte_flag & cryptomatte_layer) {
      for (const std::string &pass_name : Film::pass_to_render_pass_names(eevee_pass, view_layer))
      {
        RE_engine_register_pass(
            engine, scene, view_layer, pass_name.c_str(), 4, "rgba", SOCK_RGBA);
      }
    }
  };
  register_cryptomatte_passes(VIEW_LAYER_CRYPTOMATTE_OBJECT, EEVEE_RENDER_PASS_CRYPTOMATTE_OBJECT);
  register_cryptomatte_passes(VIEW_LAYER_CRYPTOMATTE_ASSET, EEVEE_RENDER_PASS_CRYPTOMATTE_ASSET);
  register_cryptomatte_passes(VIEW_LAYER_CRYPTOMATTE_MATERIAL,
                              EEVEE_RENDER_PASS_CRYPTOMATTE_MATERIAL);
}

void Instance::light_bake_irradiance(
    Object &probe,
    FunctionRef<void()> context_enable,
    FunctionRef<void()> context_disable,
    FunctionRef<bool()> stop,
    FunctionRef<void(LightProbeGridCacheFrame *, float progress)> result_update)
{
  BLI_assert(is_baking());

  DRWContext draw_ctx(DRWContext::CUSTOM, depsgraph);
  this->draw_ctx = &draw_ctx;

  auto custom_pipeline_wrapper = [&](FunctionRef<void()> callback) {
    context_enable();
    DRW_custom_pipeline_begin(draw_ctx, depsgraph);
    callback();
    DRW_custom_pipeline_end(draw_ctx);
    context_disable();
  };

  auto context_wrapper = [&](FunctionRef<void()> callback) {
    context_enable();
    callback();
    context_disable();
  };

  volume_probes.bake.init(probe);

  custom_pipeline_wrapper([&]() {
    drw_debug_clear();
    this->render_sync();
    while ((materials.queued_shaders_count > 0) || (materials.queued_textures_count > 0)) {
      GPU_pass_cache_wait_for_all();
      /** WORKAROUND: Re-sync now that all shaders are compiled. */
      /* This may need to happen more than once, since actual materials may require more passes
       * (eg. volume ones) than the fallback material used for queued passes. */
      /* TODO(@pragma37): There seems to be an issue where multiple `step_object_sync` calls on the
       * same step can cause mismatching `has_motion` values between sync. */
      render_sync();
    }
    /* Sampling module needs to be initialized to computing lighting. */
    sampling.init(probe);
    sampling.step();
    uniform_data.push_update();

    {
      /* Critical section. Potential gpu::Shader concurrent usage. */
      DRW_submission_start();

      DebugScope debug_scope(debug_scope_irradiance_setup, "EEVEE.irradiance_setup");

      capture_view.render_world();

      volume_probes.bake.surfels_create(probe);

      if (volume_probes.bake.should_break()) {
        DRW_submission_end();
        return;
      }

      volume_probes.bake.surfels_lights_eval();

      volume_probes.bake.clusters_build();
      volume_probes.bake.irradiance_offset();

      DRW_submission_end();
    }

    /* Avoid big setup job to be queued with the sampling commands. */
    GPU_flush();
  });

  if (volume_probes.bake.should_break()) {
    return;
  }

  sampling.init(probe);

  /* Start with 1 sample and progressively ramp up. */
  float time_per_sample_ms_smooth = 16.0f;
  double last_update_timestamp = BLI_time_now_seconds();
  while (!sampling.finished()) {
    context_wrapper([&]() {
      DebugScope debug_scope(debug_scope_irradiance_sample, "EEVEE.irradiance_sample");

      int remaining_samples = sampling.sample_count() - sampling.sample_index();
      /* In background mode, assume we don't need as much interactivity. */
      int time_budget_ms = G.background ? 32 : 16;
      /* Batch ray cast. Avoids too much overhead of the context switch. */
      int sample_count_in_batch = ceilf(time_budget_ms / max(0.1f, time_per_sample_ms_smooth));
      /* Avoid batching too many rays, keep system responsive in case of bad values. */
      sample_count_in_batch = std::min({32, sample_count_in_batch, remaining_samples});

      CLOG_INFO(&Instance::log, "IrradianceBake: Casting %d rays.", sample_count_in_batch);

      double time_it_begin_ms = BLI_time_now_seconds() * 1000.0;
      for (int i = 0; i < sample_count_in_batch && !sampling.finished(); i++) {
        sampling.step();
        {
          /* Critical section. Potential gpu::Shader concurrent usage. */
          DRW_submission_start();

          volume_probes.bake.raylists_build();
          volume_probes.bake.propagate_light();
          volume_probes.bake.irradiance_capture();

          DRW_submission_end();
        }
      };
      /* We use GPU_finish to take into account the GPU processing time. */
      /* TODO(fclem): Could use timer queries to keep pipelining of GPU commands if that become a
       * real bottleneck. */
      GPU_finish();
      double time_it_end_ms = BLI_time_now_seconds() * 1000.0;

      float time_per_sample_ms = float(time_it_end_ms - time_it_begin_ms) / sample_count_in_batch;
      /* Exponential average. */
      time_per_sample_ms_smooth = interpolate(time_per_sample_ms_smooth, time_per_sample_ms, 0.7f);

      if (sampling.finished()) {
        result_update(volume_probes.bake.read_result_packed(), 1.0f);
      }
      else {
        double time_since_last_update_ms = BLI_time_now_seconds() - last_update_timestamp;
        /* Only readback every 1 second. This readback is relatively expensive. */
        if (time_since_last_update_ms > 1.0) {
          float progress = sampling.sample_index() / float(sampling.sample_count());
          result_update(volume_probes.bake.read_result_unpacked(), progress);
          last_update_timestamp = BLI_time_now_seconds();
        }
      }
    });

    if (stop()) {
      return;
    }
  }
}

/** \} */

}  // namespace blender::eevee
