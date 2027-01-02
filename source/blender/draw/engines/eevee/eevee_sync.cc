/* SPDX-FileCopyrightText: 2021 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 *
 * Converts the different renderable object types to draw-calls.
 */

#include <algorithm>
#include <climits>
#include <cstdint>

#include "BKE_attribute.hh"
#include "BKE_material.hh"
#include "BKE_mesh.hh"
#include "BKE_modifier.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"
#include "BKE_node_tree_zones.hh"
#include "BKE_paint.hh"
#include "BKE_paint_bvh.hh"
#include "BKE_subdiv_modifier.hh"

#include "DEG_depsgraph_query.hh"

#include "DNA_curves_types.h"
#include "DNA_modifier_types.h"
#include "DNA_particle_types.h"
#include "DNA_pointcloud_types.h"

#include "GPU_capabilities.hh"
#include "DNA_volume_types.h"

#include "draw_cache.hh"
#include "draw_common.hh"
#include "draw_sculpt.hh"

#include "eevee_instance.hh"
#include "eevee_vertex_field_topology.hh"

namespace blender::eevee {

/* -------------------------------------------------------------------- */
/** \name Recalc
 *
 * \{ */

ObjectHandle SyncModule::sync_object(const ObjectRef &ob_ref,
                                     const ResourceHandleRange &res_handle,
                                     uint sub_key)
{
  return ObjectHandle(ob_ref, res_handle, inst_.get_recalc_flags(ob_ref), sub_key);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Common
 * \{ */

static inline void geometry_call(PassMain::Sub *sub_pass,
                                 draw::Batch *geom,
                                 ResourceHandleRange resource_handle)
{
  if (sub_pass != nullptr) {
    sub_pass->draw(geom, resource_handle);
  }
}

static inline void geometry_volume_call(PassMain::Sub *pass,
                                        GPUMaterial *gpumat,
                                        Scene *scene,
                                        Object *ob,
                                        draw::Batch *geom,
                                        ResourceHandle res_handle)
{
  BLI_assert(ob->type != OB_VOLUME);
  if (pass != nullptr) {
    PassMain::Sub *object_pass = volume_sub_pass(*pass, scene, ob, gpumat);
    if (object_pass != nullptr) {
      object_pass->draw(geom, {ResourceID(res_handle)});
    }
  }
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Common Helpers
 * \{ */

void SyncModule::sync_common_passes(const Material &material,
                                    FunctionRef<void(const MaterialPass &)> sync_cb)
{
  sync_cb(material.shadow);
  sync_cb(material.shading);
  sync_cb(material.prepass);

  sync_cb(material.capture);
  sync_cb(material.lightprobe_sphere_prepass);
  sync_cb(material.lightprobe_sphere_shading);
  sync_cb(material.planar_probe_prepass);
  sync_cb(material.planar_probe_shading);
}

void SyncModule::sync_volume_passes(const ObjectHandle &ob_handle,
                                    const Material &material,
                                    FunctionRef<void(const MaterialPass &, int)> sync_cb)
{
  if (material.volume_occupancy.gpumat == nullptr || material.volume_material.gpumat == nullptr) {
    return;
  }

  blender::Material *blender_mat = GPU_material_get_material(material.volume_material.gpumat);

  for (int instance : IndexRange(ob_handle.instances_count())) {
    /* TODO(fclem): This is against design. Sync shouldn't depend on view properties (camera). */
    VolumeLayer *layer = inst_.pipelines.volume.register_and_get_layer(
        VolumeObjectBounds(inst_.camera, ob_handle, instance));

    if (!layer) {
      continue;
    }

    sync_cb(MaterialPass{material.volume_occupancy.gpumat,
                         layer->occupancy_add(
                             ob_handle.object, blender_mat, material.volume_occupancy.gpumat)},
            instance);

    sync_cb(MaterialPass{material.volume_material.gpumat,
                         layer->material_add(
                             ob_handle.object, blender_mat, material.volume_material.gpumat)},
            instance);
  }
}

void SyncModule::sync_alpha_blended_passes(const ObjectHandle &ob_handle,
                                           const Material &material,
                                           FunctionRef<void(const MaterialPass &, int)> sync_cb)
{
  const bool hide_on_camera = ob_handle.object->visibility_flag & OB_HIDE_CAMERA;
  if (hide_on_camera || !material.is_alpha_blend_transparent) {
    return;
  }

  blender::Material *blender_mat = GPU_material_get_material(material.shading.gpumat);

  for (int instance : IndexRange(ob_handle.instances_count())) {
    PassMain::Sub *prepass = nullptr;
    PassMain::Sub *matpass = nullptr;

    inst_.pipelines.forward.transparent_add(ob_handle.object,
                                            ob_handle.object_to_world(instance).location(),
                                            blender_mat,
                                            material.shading.gpumat,
                                            prepass,
                                            matpass);

    sync_cb(MaterialPass{material.overlap_masking.gpumat, prepass}, instance);
    sync_cb(MaterialPass{material.shading.gpumat, matpass}, instance);
  }
}

void SyncModule::sync_common(const ObjectHandle &ob_handle,
                             Span<Material *> materials,
                             Span<GPUMaterial *> gpu_materials,
                             const bool use_bounds)
{
  bool has_volume = false;
  bool is_alpha_blend = false;
  bool has_transparent_shadows = false;
  bool has_time_dependent_shadows = false;
  bool has_shadow_offset = false;
  float inflate_bounds = 0.0f;

  for (const Material *material : materials) {
    has_volume |= material->has_volume;
    if (material->has_volume && !material->has_surface) {
      continue;
    }

    GPUMaterial *gpu_material = material->shading.gpumat;
    blender::Material *bl_material = GPU_material_get_material(gpu_material);

    const bool has_displacement = GPU_material_has_displacement_output(gpu_material) &&
                                  (bl_material->displacement_method != MA_DISPLACEMENT_BUMP);
    const bool has_time_node = GPU_material_flag_get(gpu_material, GPU_MATFLAG_SCENE_TIME);
    const bool mat_has_shadow_offset = GPU_material_flag_get(gpu_material,
                                                             GPU_MATFLAG_SHADOW_OFFSET);

    is_alpha_blend |= material->is_alpha_blend_transparent;
    has_transparent_shadows |= material->has_transparent_shadows;
    has_shadow_offset |= mat_has_shadow_offset;
    has_time_dependent_shadows |= has_time_node && (material->has_transparent_shadows ||
                                                    has_displacement || mat_has_shadow_offset);

    if (has_displacement || mat_has_shadow_offset) {
      inflate_bounds = math::max(inflate_bounds, bl_material->inflate_bounds);
    }

    inst_.cryptomatte.sync_material(bl_material);
  }

  inst_.cryptomatte.sync_object(ob_handle);

  inst_.shadows.sync_object(ob_handle,
                            is_alpha_blend,
                            has_transparent_shadows,
                            has_time_dependent_shadows,
                            has_shadow_offset);

  if (has_volume) {
    inst_.volume.object_sync(ob_handle);
  }

  if (use_bounds && inflate_bounds != 0.0f) {
    inst_.manager->update_handle_bounds(ob_handle.res_handle, ob_handle, inflate_bounds);
  }
  else if (!use_bounds) {
    if (const auto box = skinning.bounds(*ob_handle.object)) {
      const float3 center = (box->min + box->max) * 0.5f;
      const float3 half = (box->max - box->min) * 0.5f;
      const float3 pad = (math::abs(center) + half + float3(1.0f)) * 1e-5f;
      for (const int id : ob_handle.res_handle.id_range()) {
        inst_.manager->bounds_buf.current()[id].sync(center, half + pad + float3(inflate_bounds));
      }
      static CLG_LogRef log = {"eevee.skinning"};
      CLOG_DEBUG(&log, "posed bounds center %.4f %.4f %.4f half %.4f %.4f %.4f",
                 center.x, center.y, center.z, half.x, half.y, half.z);
    }
  }

  inst_.manager->extract_object_attributes(ob_handle.res_handle, ob_handle, gpu_materials);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Mesh
 * \{ */

struct InstanceOutputDraw {
  GPUMaterial *gpu_material;
  int material_slot;
  int count;
  bool back_faces_only;
  bool smooth;
  bool before_original;
  MaterialFrameBufferKey zone_key;
  InstanceStencilSettings stencil;
  InstanceFieldBinding fields = {};
};

static void collect_instance_outputs(Instance &inst,
                                     blender::Material *material,
                                     int material_slot,
                                     const Mesh *mesh,
                                     const Object *object,
                                     Vector<InstanceOutputDraw, 2> &r_draws)
{
  if (material == nullptr || material->nodetree == nullptr) {
    return;
  }
  const bNodeTree &tree = *material->nodetree;
  tree.ensure_topology_cache();
  if (tree.nodes_by_type("ShaderNodeInstanceOutputInput"_ustr).is_empty()) {
    return;
  }
  const bke::bNodeTreeZones *zones = tree.zones();
  if (zones == nullptr) {
    return;
  }
  for (const bke::bNodeTreeZone *zone : zones->root_zones) {
    const bNode *input = zone->input_node();
    const bNode *output = zone->output_node();
    if (input == nullptr || input->type_legacy != SH_NODE_INSTANCE_OUTPUT_INPUT ||
        output == nullptr || output->type_legacy != SH_NODE_INSTANCE_OUTPUT_OUTPUT ||
        input->storage == nullptr)
    {
      continue;
    }
    const auto &storage = *static_cast<const NodeShaderInstanceOutputInput *>(input->storage);
    if (storage.output_node_id != output->identifier) {
      continue;
    }
    const bNodeSocket *socket = bke::node_find_socket(*input, SOCK_IN, "Count"_ustr);
    if (socket == nullptr || socket->type != SOCK_INT || socket->default_value == nullptr) {
      continue;
    }
    const int count = socket->default_value_typed<bNodeSocketValueInt>()->value;
    MaterialFrameBufferKey zone_key;
    zone_key.object_uid = object->id.session_uid;
    zone_key.material_uid = DEG_get_original(material)->id.session_uid;
    zone_key.material_slot = material_slot;
    zone_key.zone_id = output->identifier;
    if (count <= 0) {
      inst.material_frame_buffer.check_zone_count(zone_key, 0);
    }
    if (count <= 0) {
      continue;
    }
    const bool use_smooth_normals = (output->custom2 & 1) == 0;
    const bool smooth = use_smooth_normals && mesh && mesh->corners_num > 0 &&
                        output->input_socket(1).is_directly_linked() &&
                        mesh->normals_domain() != bke::MeshNormalDomain::Face &&
                        uint64_t(mesh->corners_num) * (uint64_t(count) + 2) <=
                            std::min<uint64_t>(INT_MAX, GPU_max_storage_buffer_size() / sizeof(float4));
    const auto mode = nodes::instance_stencil::mode(output->custom1);
    const float distance = mode == nodes::instance_stencil::Test ? output->custom3 : 0.0f;
    GPUMaterial *gpu_material = inst.shaders.instance_output_shader_get(
        material, output->identifier, smooth, distance > 0.0f);
    if (gpu_material != nullptr && GPU_material_status(gpu_material) == GPU_MAT_SUCCESS) {
      const bool back_faces_only = (output->custom1 & SHD_INSTANCE_OUTPUT_BACK_FACES_ONLY) != 0;
      const bool before_original = (output->custom1 & SHD_INSTANCE_OUTPUT_BEFORE_ORIGINAL) &&
                                   (GPU_material_flag_get(gpu_material, GPU_MATFLAG_TRANSPARENT) ||
                                    GPU_material_flag_get(gpu_material, GPU_MATFLAG_HOLDOUT));
      const InstanceStencilSettings stencil{
          mode,
          nodes::instance_stencil::reference(output->custom1),
          bool(output->custom1 & nodes::instance_stencil::cull_back),
          bool(output->custom1 & nodes::instance_stencil::isolate_root),
          distance,
          int(output->custom4),
          mode == nodes::instance_stencil::Test && (output->custom2 & nodes::instance_stencil::nearest)};
      r_draws.append({gpu_material,
                      material_slot,
                      count,
                      back_faces_only,
                      smooth,
                      before_original && stencil.mode == nodes::instance_stencil::None,
                      zone_key,
                      stencil});
    }
  }
}

void SyncModule::sync_mesh(const ObjectRef &ob_ref)
{
  if (!inst_.use_surfaces) {
    return;
  }

  if ((ob_ref.object->dt < OB_SOLID) &&
      (inst_.is_viewport() && inst_.v3d->shading.type != OB_RENDER))
  {
    /** Do not render objects with display type lower than solid when in material preview mode. */
    return;
  }

  const ArmatureModifierData *skin = BKE_object_gpu_skinning_modifier(
      *inst_.scene, *ob_ref.object, DEG_get_mode(inst_.depsgraph) == DAG_EVAL_RENDER);
  /* Start unbounded until sync_common has the pose and material displacement margin.
   * Overlays using CPU positions must keep their separate rest bounds. */
  const bool use_bounds = skin == nullptr;
  const ResourceHandleRange mesh_handle = use_bounds ?
                                              inst_.manager->unique_handle(ob_ref) :
                                              inst_.manager->resource_handle(ob_ref, 0.0f, false);
  ObjectHandle ob_handle = sync_object(ob_ref, mesh_handle);
  auto surface_batch = [&](draw::Batch *source) {
    if (!skin) {
      return source;
    }
    return skinning.batch(*ob_ref.object,
                          *skin->object,
                          DRW_object_get_data_for_drawing<Mesh>(*ob_ref.object),
                          source);
  };

  bool has_motion = inst_.velocity.step_object_sync(ob_handle);

  MaterialArray &material_array = inst_.materials.material_array_get(ob_handle, has_motion);

  Span<draw::Batch *> mat_geom = DRW_cache_object_surface_material_get(
      ob_handle.object, material_array.gpu_materials);
  if (mat_geom.is_empty()) {
    return;
  }

  Vector<Material *, 8> synced_materials;
  Vector<std::pair<Material *, draw::Batch *>, 4> blended_surfaces;
  Vector<InstanceOutputDraw, 2> instance_outputs;
  const Mesh *matbuf_mesh = nullptr;
  MaterialFrameBufferTopology *matbuf_topology = nullptr;
  if (!inst_.camera.is_panoramic() &&
      ob_handle.object->type == OB_MESH && ob_handle.object->mode == OB_MODE_OBJECT &&
      !ob_ref.is_dupli() && !ob_ref.is_range())
  {
    const Mesh &mesh = DRW_object_get_data_for_drawing<Mesh>(*ob_handle.object);
    if (!BKE_subsurf_modifier_has_gpu_subdiv(&mesh)) {
      matbuf_mesh = &mesh;
    }
  }

  for (const int i : material_array.gpu_materials.index_range()) {
    if (mat_geom[i] == nullptr) {
      continue;
    }
    draw::Batch *geom = surface_batch(mat_geom[i]);

    Material &material = material_array.materials[i];
    synced_materials.append(&material);

    const int64_t zone_start = instance_outputs.size();

    if (!(ob_handle.object->visibility_flag & OB_HIDE_CAMERA)) {
      blender::Material *blender_mat = inst_.materials.material_override;
      if (blender_mat == nullptr) {
        blender_mat = BKE_object_material_get_eval(ob_handle.object, i + 1);
      }
      collect_instance_outputs(inst_, blender_mat, i, matbuf_mesh,
                               DEG_get_original(ob_handle.object), instance_outputs);
    }
    Vector<InstanceFieldBinding *, 2> consumers;
    for (InstanceOutputDraw &zone : instance_outputs.as_mutable_span().drop_front(zone_start)) {
      if (GPU_material_flag_get(zone.gpu_material, GPU_MATFLAG_FRAME_BUFFER)) {
        zone.fields.material = zone.gpu_material;
        bool needs_mesh = GPU_material_flag_get(zone.gpu_material, GPU_MATFLAG_VERTEX_TOPOLOGY);
        for (const auto &state : GPU_material_frame_buffers(zone.gpu_material)) {
          needs_mesh |= !state.is_instance;
        }
        if (needs_mesh) {
          consumers.append(&zone.fields);
        }
      }
    }

    if (material.has_volume) {
      sync_volume_passes(ob_handle, material, [&](const MaterialPass &pass, int instance) {
        geometry_volume_call(pass.sub_pass,
                             pass.gpumat,
                             inst_.scene,
                             ob_handle.object,
                             geom,
                             ob_handle.res_handle.sub_handle(instance));
      });

      /* Do not render surface if we are rendering a volume object
       * and do not have a surface closure. */
      if (!material.has_surface) {
        continue;
      }
    }

    sync_common_passes(material, [&](const MaterialPass &pass) {
      if (pass.sub_pass == nullptr || pass.gpumat == nullptr) {
        geometry_call(pass.sub_pass, geom, ob_handle.res_handle);
        return;
      }
      if (&pass != &material.shading) {
        inst_.material_frame_buffer.draw(*pass.sub_pass, pass.gpumat, *geom, ob_handle.res_handle);
        return;
      }

      MaterialFrameBufferKey key;
      Span<int> corner_verts;
      if (matbuf_mesh &&
          (!consumers.is_empty() || GPU_material_flag_get(pass.gpumat, GPU_MATFLAG_FRAME_BUFFER)))
      {
        const Object *orig_ob = DEG_get_original(ob_handle.object);
        if (orig_ob) {
          key.object_uid = orig_ob->id.session_uid;
          if (orig_ob->data) {
            key.mesh_uid = static_cast<const ID *>(orig_ob->data)->session_uid;
          }
        }
        if (const blender::Material *mat = GPU_material_get_material(pass.gpumat)) {
          key.material_uid = mat->id.session_uid;
        }
        if (!matbuf_topology) {
          matbuf_topology = &inst_.material_frame_buffer.topology_for(
              key.object_uid, *matbuf_mesh, int(material_array.gpu_materials.size()));
        }
        key.material_slot = i;
        key.topology_fingerprint = matbuf_topology->fingerprint;
        corner_verts = matbuf_mesh->corner_verts();
      }
      inst_.material_frame_buffer.draw(*pass.sub_pass,
                                       pass.gpumat,
                                       *geom,
                                       ob_handle.res_handle,
                                       key,
                                       matbuf_topology,
                                       corner_verts,
                                       consumers,
                                       pass.screen_pass);
    });

    if (material.is_alpha_blend_transparent) {
      /* Instance batch requests can invalidate the native batch span. */
      blended_surfaces.append({&material, geom});
    }
  }

  const auto draw_original = [&]() {
    for (const auto &[material, geom] : blended_surfaces) {
      sync_alpha_blended_passes(ob_handle, *material, [&](const MaterialPass &pass, int instance) {
        geometry_call(pass.sub_pass, geom, ob_handle.res_handle.sub_handle(instance));
      });
    }
  };
  const bool has_before = !blended_surfaces.is_empty() &&
                          std::ranges::any_of(instance_outputs, &InstanceOutputDraw::before_original);
  if (!has_before) {
    draw_original();
  }
  sync_common(ob_handle, synced_materials.as_span(), material_array.gpu_materials, use_bounds);

  if (instance_outputs.is_empty()) {
    return;
  }

  /* Instance Position can move the mesh outside the source bounds. Keep native culling intact
   * by giving the generated layers their own handle range with the same source transforms. */
  const ResourceHandleRange instance_handles = inst_.manager->resource_handle(
      ob_handle, 0.0f, /*use_bounds=*/false);
  Vector<GPUMaterial *, 8> slot_materials(material_array.gpu_materials.size(), nullptr);
  Vector<GPUMaterial *, 8> instance_materials;
  const auto draw_instance = [&](const InstanceOutputDraw &draw) {
    /* Mesh attributes accumulate across requests. Each request selects the right batch for this
     * shader. The native batch span is no longer needed. */
    slot_materials[draw.material_slot] = draw.gpu_material;
    const Span<draw::Batch *> batches = DRW_cache_object_surface_material_get(
        ob_handle.object, slot_materials);
    slot_materials[draw.material_slot] = nullptr;
    if (draw.material_slot >= batches.size() || batches[draw.material_slot] == nullptr) {
      return;
    }
    draw::Batch *geometry = surface_batch(batches[draw.material_slot]);
    instance_materials.append(draw.gpu_material);
    Vector<int4> fans;
    if (draw.smooth) {
      fans = instance_normal_fans(*matbuf_mesh, draw.material_slot, int(slot_materials.size()));
    }

    for (const int instance : IndexRange(ob_handle.instances_count())) {
      PassMain::Sub *prepass = nullptr;
      PassMain::Sub *pass = nullptr;
      inst_.pipelines.forward.transparent_add(ob_handle.object,
                                              ob_handle.object_to_world(instance).location(),
                                              GPU_material_get_material(draw.gpu_material),
                                              draw.gpu_material,
                                              prepass,
                                              pass,
                                              /*is_instance_output=*/true,
                                              draw.back_faces_only,
                                              draw.stencil);
      if (pass != nullptr) {
        InstanceFieldBinding fields = draw.fields;
        if (GPU_material_flag_get(draw.gpu_material, GPU_MATFLAG_INSTANCE_STATE)) {
          inst_.material_frame_buffer.check_zone_count(draw.zone_key, draw.count);
          inst_.material_frame_buffer.prepare_zone(draw.zone_key, fields, *geometry,
              ResourceHandleRange(instance_handles.sub_handle(instance)), draw.count, draw.smooth);
        }
        const ResourceHandleRange handle(instance_handles.sub_handle(instance));
        if (draw.smooth) {
          inst_.material_frame_buffer.bind_normals(
              *pass, draw.gpu_material, *geometry, handle, fields, fans, draw.count, prepass);
        }
        for (PassMain::Sub *target : {prepass, pass}) {
          if (!target) {
            continue;
          }
          if (fields.material) {
            inst_.material_frame_buffer.bind_instance(*target, fields);
          }
          target->draw(geometry, draw.count, -1, -1, handle, 0, "instance_output_first");
        }
      }
    }
  };

  /* PassSortable breaks equal object depths by sub-pass creation order. Keep the native
   * prepass and color together, without biasing the sort key relative to other objects. */
  if (has_before) {
    for (const InstanceOutputDraw &draw : instance_outputs) {
      if (draw.before_original) {
        draw_instance(draw);
      }
    }
    draw_original();
  }
  /* Auto retains the existing behavior, which is also the explicit After Original order. */
  for (const InstanceOutputDraw &draw : instance_outputs) {
    if (!has_before || !draw.before_original) {
      draw_instance(draw);
    }
  }
  inst_.manager->extract_object_attributes(instance_handles, ob_handle, instance_materials);
}

bool SyncModule::sync_sculpt(const ObjectRef &ob_ref)
{
  if (!inst_.use_surfaces) {
    return false;
  }

  bool pbvh_draw = BKE_sculptsession_use_pbvh_draw(ob_ref.object, inst_.rv3d) &&
                   !inst_.is_image_render;
  if (!pbvh_draw) {
    return false;
  }

  ObjectHandle ob_handle = sync_object(ob_ref, inst_.manager->unique_handle_for_sculpt(ob_ref));

  bool has_motion = false;
  MaterialArray &material_array = inst_.materials.material_array_get(ob_handle, has_motion);

  Vector<Material *, 8> synced_materials;

  for (SculptBatch &batch :
       sculpt_batches_per_material_get(ob_ref.object, material_array.gpu_materials))
  {
    if (batch.batch == nullptr) {
      continue;
    }

    draw::Batch *geom = batch.batch;

    Material &material = material_array.materials[batch.material_slot];
    synced_materials.append(&material);

    if (material.has_volume) {
      sync_volume_passes(ob_handle, material, [&](const MaterialPass &pass, int instance) {
        geometry_volume_call(pass.sub_pass,
                             pass.gpumat,
                             inst_.scene,
                             ob_handle.object,
                             geom,
                             ob_handle.res_handle.sub_handle(instance));
      });

      /* Do not render surface if we are rendering a volume object
       * and do not have a surface closure. */
      if (!material.has_surface) {
        continue;
      }
    }

    sync_common_passes(material, [&](const MaterialPass &pass) {
      if (pass.sub_pass && pass.gpumat) {
        inst_.material_frame_buffer.draw(
            *pass.sub_pass, pass.gpumat, *geom, ob_handle.res_handle, {}, nullptr, {}, {}, pass.screen_pass);
      }
      else {
        geometry_call(pass.sub_pass, geom, ob_handle.res_handle);
      }
    });

    sync_alpha_blended_passes(ob_handle, material, [&](const MaterialPass &pass, int instance) {
      geometry_call(pass.sub_pass, geom, ob_handle.res_handle.sub_handle(instance));
    });
  }

  sync_common(ob_handle, synced_materials.as_span(), material_array.gpu_materials);

  return true;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Point Cloud
 * \{ */

void SyncModule::sync_pointcloud(const ObjectRef &ob_ref)
{
  const int material_slot = POINTCLOUD_MATERIAL_NR;

  ObjectHandle ob_handle = sync_object(ob_ref, inst_.manager->unique_handle(ob_ref));

  bool has_motion = inst_.velocity.step_object_sync(ob_handle);
  eMaterialGeometry mat_geom_type = to_pointcloud_material_geometry(ob_ref.object);

  Material material = inst_.materials.material_get(
      ob_handle, has_motion, material_slot - 1, mat_geom_type);

  auto drawcall_add = [&](const MaterialPass &matpass, bool dual_sided = false) {
    if (matpass.sub_pass == nullptr) {
      return;
    }

    PassMain::Sub &object_pass = matpass.sub_pass->sub("Point Cloud Sub Pass");
    draw::Batch *geometry = pointcloud_sub_pass_setup(
        object_pass, ob_ref, ob_handle.res_handle, matpass.gpumat);

    if (dual_sided) {
      /* WORKAROUND: Hack to generate backfaces. Should also be baked into the Index Buf too at
       * some point in the future. */
      object_pass.push_constant("ptcloud_backface", false);
      object_pass.draw(geometry, ob_handle.res_handle);
      object_pass.push_constant("ptcloud_backface", true);
      object_pass.draw(geometry, ob_handle.res_handle);
    }
    else {
      object_pass.push_constant("ptcloud_backface", false);
      object_pass.draw(geometry, ob_handle.res_handle);
    }
  };

  if (material.has_volume) {
    /* Volumes not supported for now. */
    /* NOTE: Point Cloud volumes used to work at some point,
     * but we didn't catch the regression due to the test being disabled. :( */
    if (!material.has_surface) {
      /* Do not render surface if we are rendering a volume object
       * and do not have a surface closure. */
      return;
    }
  }

  sync_common_passes(material, [&](const MaterialPass &pass) { drawcall_add(pass); });

  sync_alpha_blended_passes(ob_handle, material, [&](const MaterialPass &pass, int /*instance*/) {
    drawcall_add(pass);
  });

  sync_common(ob_handle, {&material}, {material.shading.gpumat});
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Volume Objects
 * \{ */

void SyncModule::sync_volume(const ObjectRef &ob_ref)
{
  if (!inst_.use_volumes) {
    return;
  }

  ObjectHandle ob_handle = sync_object(ob_ref, inst_.manager->unique_handle(ob_ref));

  const int material_slot = VOLUME_MATERIAL_NR;

  /* Motion is not supported on volumes yet. */
  const bool has_motion = false;

  Material material = inst_.materials.material_get(
      ob_handle, has_motion, material_slot - 1, MAT_GEOM_VOLUME);

  if (!material.has_volume) {
    return;
  }

  /* Do not render the object if there is no attribute used in the volume.
   * This mimic Cycles behavior (see #124061). */
  ListBaseT<GPUMaterialAttribute> attr_list = GPU_material_attributes(
      material.volume_material.gpumat);
  if (attr_list.is_empty()) {
    return;
  }

  /* Use bounding box tag empty spaces. */
  draw::Batch *geom = inst_.volume.unit_cube_batch_get();
  bool is_rendered = false;

  sync_volume_passes(ob_handle, material, [&](const MaterialPass &pass, int /*instance*/) {
    if (pass.sub_pass == nullptr) {
      return;
    }
    BLI_assert_msg(!ob_handle.is_range(),
                   "volume_object_grids_init pass setup is object/instance specific.");
    PassMain::Sub *object_pass = volume_sub_pass(
        *pass.sub_pass, inst_.scene, ob_handle.object, pass.gpumat);
    if (object_pass != nullptr) {
      object_pass->draw(geom, ob_handle.res_handle);
      is_rendered = true;
    }
  });

  if (!is_rendered) {
    return;
  }

  inst_.volume.object_sync(ob_handle);

  inst_.manager->extract_object_attributes(
      ob_handle.res_handle, ob_handle, material.volume_material.gpumat);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Hair
 * \{ */

void SyncModule::sync_curves(const ObjectRef &ob_ref, HairParticleInfo const *hair_particle)
{
  if (!inst_.use_curves) {
    return;
  }

  int mat_nr = CURVES_MATERIAL_NR;
  if (hair_particle != nullptr) {
    mat_nr = hair_particle->psys.part->omat;
  }

  ObjectHandle ob_handle = hair_particle ?
                               ObjectHandle(ob_ref,
                                            inst_.manager->resource_handle_for_psys(
                                                ob_ref, ob_ref.object_to_world()),
                                            hair_particle->recalc_flags,
                                            hair_particle->sub_key) :
                               sync_object(ob_ref, inst_.manager->unique_handle(ob_ref));

  bool has_motion = inst_.velocity.step_object_sync(ob_handle, hair_particle);
  Material material = inst_.materials.material_get(
      ob_handle, has_motion, mat_nr - 1, MAT_GEOM_CURVES);

  auto drawcall_add = [&](const MaterialPass &matpass) {
    if (matpass.sub_pass == nullptr) {
      return;
    }
    if (hair_particle != nullptr) {
      PassMain::Sub &sub_pass = matpass.sub_pass->sub("Hair SubPass");
      draw::Batch *geometry = hair_sub_pass_setup(
          sub_pass, inst_.scene, ob_ref, &hair_particle->psys, &hair_particle->md, matpass.gpumat);
      sub_pass.draw(geometry, ob_handle.res_handle);
    }
    else {
      PassMain::Sub &sub_pass = matpass.sub_pass->sub("Curves SubPass");
      const char *error = nullptr;
      draw::Batch *geometry = curves_sub_pass_setup(
          sub_pass, inst_.scene, ob_ref.object, error, matpass.gpumat);
      if (error) {
        inst_.info_append(error);
      }
      sub_pass.draw(geometry, ob_handle.res_handle);
    }
  };

  if (material.has_volume) {
    /* Volumes not supported for now. */
    if (!material.has_surface) {
      /* Do not render surface if we are rendering a volume object
       * and do not have a surface closure. */
      return;
    }
  }

  sync_common_passes(material, [&](const MaterialPass &pass) { drawcall_add(pass); });

  sync_alpha_blended_passes(ob_handle, material, [&](const MaterialPass &pass, int /*instance*/) {
    drawcall_add(pass);
  });

  sync_common(ob_handle, {&material}, {material.shading.gpumat});
}

/** \} */

void foreach_hair_particle(Instance &inst, ObjectRef &ob_ref, HairHandleCallback callback)
{
  uint sub_key = 1;

  for (ModifierData &md : ob_ref.object->modifiers) {
    if (md.type == eModifierType_ParticleSystem) {
      ParticleSystem *particle_sys = reinterpret_cast<ParticleSystemModifierData *>(&md)->psys;
      ParticleSettings *part_settings = particle_sys->part;
      /* Only use the viewport drawing mode for material preview. */
      const int draw_as = (part_settings->draw_as == PART_DRAW_REND || !inst.is_viewport()) ?
                              part_settings->ren_as :
                              part_settings->draw_as;
      if (draw_as != PART_DRAW_PATH ||
          !DRW_object_is_visible_psys_in_active_context(ob_ref.object, particle_sys))
      {
        continue;
      }
      callback({md, *particle_sys, uint(particle_sys->recalc), sub_key++});
    }
  }
}

}  // namespace blender::eevee
