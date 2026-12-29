/* SPDX-FileCopyrightText: 2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 */

#include "BKE_action.hh"
#include "BKE_duplilist.hh"
#include "BKE_key.hh"
#include "BKE_lib_id.hh"
#include "BKE_modifier.hh"
#include "BLI_ghash.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_action_types.h"
#include "DNA_armature_types.h"
#include "DNA_key_types.h"
#include "GPU_material.hh"

#include "draw_handle.hh"
#include "draw_shader_shared.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name ObjectAttributes
 * \{ */

static const Object *bone_armature(const draw::ObjectRef &ref, uint32_t uid)
{
  if (!uid) {
    return BKE_object_shader_armature(ref.object);
  }
  const Depsgraph *depsgraph = DRW_context_get()->depsgraph;
  ID *id = BKE_libblock_find_session_uid(DEG_get_bmain(depsgraph), ID_OB, uid);
  return id ? DEG_get_evaluated(depsgraph, id_cast<Object *>(id)) : nullptr;
}

static float4x4 bone_space(const draw::ObjectRef &ref,
                           int instance_index,
                           const Object &rig,
                           const GPUBoneAttribute &binding)
{
  if (binding.space == 2) { /* Armature. */
    return float4x4::identity();
  }
  float4x4 transform = rig.object_to_world();
  const float4x4 model = ref.object_to_world(instance_index);
  if (!binding.armature_uid && ref.is_dupli()) {
    /* Auto follows the instance; an explicitly referenced rig stays in its own world. */
    const Depsgraph *graph = DRW_context_get()->depsgraph;
    const Object *source = DEG_get_evaluated(graph, DEG_get_original(ref.object));
    transform = model * source->world_to_object() * transform;
  }
  return binding.space == 1 ? math::invert(model) * transform : transform;
}

static float3 bone_value(const bPoseChannel &channel,
                         const Bone &bone,
                         const float4x4 &space,
                         GPUBoneOutput output)
{
  using Output = GPUBoneOutput;
  if (output == Output::EXISTS) {
    return float3(1.0f);
  }
  if (output == Output::TAIL) {
    return math::transform_point(space, float3(channel.pose_tail));
  }
  if (output >= Output::REST_X) {
    const float4x4 rest = space * float4x4(bone.arm_mat);
    return rest[int(output) - int(Output::REST_X)].xyz();
  }
  const float4x4 pose = space * float4x4(channel.pose_mat);
  if (output == Output::HEAD) {
    return pose.location();
  }
  if (output >= Output::POSE_X) {
    return pose[int(output) - int(Output::POSE_X)].xyz();
  }
  if (output == Output::SCALE) {
    return math::to_scale(pose);
  }
  /* Keep Y on the bone and remove shear for the unit axes and XYZ rotation only. */
  const float3x3 basis = math::normalize(math::orthogonalize(float3x3(pose), math::Axis::Y));
  if (output == Output::ROTATION) {
    return float3(math::to_euler(basis));
  }
  return basis[int(output) - int(Output::X_AXIS)];
}

bool ObjectAttribute::sync(const draw::ObjectRef &ref,
                           const GPUUniformAttr &attr,
                           int instance_index)
{
  /* This function mirrors `lookup_instance_property` in `cycles/blender/blender_object.cpp`. */
  hash_code = attr.hash_code;
  if (attr.is_shape_key) {
    Key *key = ref.object->type == OB_MESH ? BKE_key_from_object(ref.object) : nullptr;
    const KeyBlock *block = key && key->type == KEY_RELATIVE ?
                                BKE_keyblock_find_name(key, attr.name) :
                                nullptr;
    if (!block) {
      return false;
    }
    data_x = data_y = data_z = block->curval;
    data_w = 1.0f;
    return true;
  }
  if (attr.bone.output != GPUBoneOutput::None) {
    const Object *rig = bone_armature(ref, attr.bone.armature_uid);
    const bPoseChannel *channel = rig && rig->type == OB_ARMATURE && rig->pose ?
                                      BKE_pose_channel_find_name(rig->pose, attr.name) :
                                      nullptr;
    const Bone *bone = channel ? channel->bone_get(*rig) : nullptr;
    if (!bone) {
      return false;
    }
    const float3 value = bone_value(
        *channel, *bone, bone_space(ref, instance_index, *rig, attr.bone), attr.bone.output);
    data_x = value.x;
    data_y = value.y;
    data_z = value.z;
    data_w = 1.0f;
    return true;
  }
  return ref.find_rgba_attribute(attr, instance_index, &data_x);
}

bool ObjectAttribute::sync(const draw::ObjectRef &ref,
                           const char *name,
                           bool use_dupli,
                           int instance_index)
{
  /* Mimic gpu_node_graph_add_uniform_attribute */
  hash_code = BLI_ghashutil_strhash_p(name) << 1 | (use_dupli ? 0 : 1);
  return ref.find_rgba_attribute(name, use_dupli, instance_index, &data_x);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name LayerAttributes
 * \{ */

bool LayerAttribute::sync(const Scene *scene, const ViewLayer *layer, const GPULayerAttr &attr)
{
  hash_code = attr.hash_code;

  return BKE_view_layer_find_rgba_attribute(scene, layer, attr.name, &data.x);
}

/** \} */

}  // namespace blender
