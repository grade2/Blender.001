/* SPDX-FileCopyrightText: 2021 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 */

#include <cmath>

#include "BKE_lib_id.hh"

#include "DNA_light_types.h"
#include "DNA_object_types.h"
#include "DEG_depsgraph_query.hh"
#include "NOD_shader.h"

#include "eevee_instance.hh"

namespace blender::eevee {

/* -------------------------------------------------------------------- */
/** \name World
 *
 * \{ */

World::~World()
{
  if (default_world_ != nullptr) {
    BKE_id_free(nullptr, default_world_);
  }
}

blender::World *World::default_world_get()
{
  if (default_world_ == nullptr) {
    default_world_ = BKE_id_new_nomain<blender::World>("EEVEE default world");

    default_world_->gpumaterial.clear_no_delete();
  }
  return default_world_;
}

blender::World *World::scene_world_get()
{
  return (inst_.scene->world != nullptr) ? inst_.scene->world : default_world_get();
}

float World::sun_threshold()
{
  /* No sun extraction during baking. */
  if (inst_.is_baking()) {
    return 0.0;
  }

  float sun_threshold = scene_world_get()->sun_threshold;
  if (inst_.use_studio_light()) {
    /* Do not call `lookdev_world_.intensity_get()` as it might not be initialized yet. */
    sun_threshold *= inst_.v3d->shading.studiolight_intensity;
  }
  return sun_threshold;
}

float3 World::sun_direction(const Object &object)
{
  if (object.type != OB_LAMP || !object.data ||
      id_cast<const blender::Light *>(object.data)->type != LA_SUN)
  {
    return float3(0.0f);
  }
  const float3 axis = object.object_to_world().z_axis();
  const float length_squared = math::length_squared(axis);
  if (!(length_squared > 0.0f) || !std::isfinite(length_squared)) {
    return float3(0.0f);
  }
  return axis / math::sqrt(length_squared);
}

static bool sync_sun_directions(GPUMaterial *material, Vector<float3> &previous)
{
  const Span<const Object *> objects = GPU_material_sun_objects(material);
  /* GPUMaterials are shared between views, but each view owns its own probe history. */
  bool changed = previous.size() != objects.size();
  previous.resize(objects.size(), float3(0.0f));
  for (const int64_t i : objects.index_range()) {
    changed |= assign_if_different(previous[i], World::sun_direction(*objects[i]));
  }
  if (!objects.is_empty()) {
    /* A newly compiled material also needs values when this view saw no change. */
    GPU_material_update_sun_directions(material, previous);
  }
  return changed;
}

void World::sync()
{
  realtime_sky.begin_sync();
  bool has_update = false;

  WorldHandle wo_handle = {inst_.scene->world ? inst_.get_recalc_flags(*inst_.scene->world) : 0};
  /* Detect world update before overriding it. */
  has_update = wo_handle.recalc != 0;

  bool wait_ready = true;  // TODO !inst_.is_image_render;

  /* Sync volume first since its result can override the surface world. */
  sync_volume(wo_handle, wait_ready);

  blender::World *bl_world;
  if (inst_.use_studio_light()) {
    has_update |= lookdev_world_.sync(LookdevParameters(inst_.v3d));
    bl_world = lookdev_world_.world_get();
  }
  else if ((inst_.view_layer->layflag & SCE_LAY_SKY) == 0 || has_volume_absorption_) {
    bl_world = default_world_get();
  }
  else {
    bl_world = scene_world_get();
  }

  blender::World *world_override = DEG_get_evaluated(inst_.depsgraph,
                                                     inst_.view_layer->world_override);
  /* An absorbing scene volume replaces the surface even with a view-layer override.
   * Keep the node tree and its GPU material cache on the same World. */
  if (world_override && !has_volume_absorption_) {
    bl_world = world_override;
    has_update |= inst_.get_recalc_flags(*world_override) != 0;
  }

  bNodeTree *ntree = (bl_world->nodetree) ? bl_world->nodetree : default_world_get()->nodetree;

  /* We have to manually test here because we have overrides. */
  blender::World *orig_world = DEG_get_original(bl_world);
  const bool world_changed = assign_if_different(prev_original_world, orig_world);
  has_update |= world_changed;

  GPUMaterial *gpumat = inst_.shaders.world_shader_get(
      bl_world, ntree, MAT_PIPE_DEFERRED, !wait_ready);

  if (GPU_material_status(gpumat) == GPU_MAT_FAILED) {
    bl_world = default_world_get();
    ntree = bl_world->nodetree;
    gpumat = inst_.shaders.world_shader_get(bl_world, ntree, MAT_PIPE_DEFERRED, !wait_ready);
  }
  has_update |= sync_sun_directions(gpumat, surface_sun_directions_);
  /* Freeze only the completed environment lighting, not the visible sky or its sampling.
   * The probe module still forces a capture on resolution or atlas changes. */
  bool cache_requested = false;
  for (const GPUScreenBuffer &buffer : GPU_material_screen_buffers(gpumat)) {
    cache_requested |= buffer.cache_probe;
  }
  const bool cache = cache_requested && inst_.is_viewport();
  const bool reuse = cache && cache_probe_ && !world_changed;
  inst_.light_probes.sync_world(bl_world, !reuse && (has_update || cache != cache_probe_));
  cache_probe_ = cache;
  if (inst_.is_viewport() && has_update) {
    inst_.sampling.reset();
  }
  if (GPU_material_status(gpumat) == GPU_MAT_QUEUED) {
    is_ready_ = false;
    return;
  }
  is_ready_ = true;

  inst_.manager->register_layer_attributes(gpumat);

  float opacity = inst_.use_studio_light() ? lookdev_world_.background_opacity_get() :
                                             inst_.film.background_opacity_get();
  float background_blur = inst_.use_studio_light() ? lookdev_world_.background_blur_get() : 0.0;

  inst_.pipelines.world.sync(gpumat, orig_world->id.session_uid);
  inst_.pipelines.background.sync(gpumat, opacity, background_blur);
}

void World::sync_volume(const WorldHandle &world_handle, bool wait_ready)
{
  /* Studio lights have no volume shader. */
  blender::World *world = inst_.use_studio_light() ? nullptr : inst_.scene->world;

  GPUMaterial *gpumat = nullptr;

  /* Only the scene world nodetree can have volume shader. */
  if (world && world->nodetree) {
    gpumat = inst_.shaders.world_shader_get(
        world, world->nodetree, MAT_PIPE_VOLUME_MATERIAL, !wait_ready);
  }

  bool had_volume = has_volume_;

  if (gpumat && (GPU_material_status(gpumat) == GPU_MAT_SUCCESS)) {
    has_volume_ = GPU_material_has_volume_output(gpumat);
    has_volume_scatter_ = GPU_material_flag_get(gpumat, GPU_MATFLAG_VOLUME_SCATTER);
    has_volume_absorption_ = GPU_material_flag_get(gpumat, GPU_MATFLAG_VOLUME_ABSORPTION);
  }
  else {
    has_volume_ = has_volume_absorption_ = has_volume_scatter_ = false;
  }

  /* World volume needs to be always synced for correct clearing of parameter buffers. */
  inst_.pipelines.world_volume.sync(gpumat);

  if (has_volume_ || had_volume) {
    const bool changed = has_volume_ && sync_sun_directions(gpumat, volume_sun_directions_);
    const uint recalc = world_handle.recalc | (changed ? uint(ID_RECALC_SHADING) : 0u);
    inst_.volume.world_sync(WorldHandle{recalc});
  }
}

/** \} */

}  // namespace blender::eevee
