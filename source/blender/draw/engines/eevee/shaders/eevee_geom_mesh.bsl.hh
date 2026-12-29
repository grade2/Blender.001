/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "draw_model.bsl.hh"
#include "eevee_attributes_mesh_lib.bsl.hh" /* IWYU pragma: export */
#include "eevee_nodetree_vert_lib.bsl.hh"
#include "eevee_pipeline.bsl.hh"
#include "eevee_reverse_z_lib.bsl.hh"
#include "eevee_surf_common.bsl.hh"
#include "eevee_velocity.bsl.hh"

namespace eevee {

struct GeomMeshVertIn {
  [[attribute(0)]] float3 pos;
  [[attribute(1)]] float3 nor;
};

struct GeomInstanceOutput {
  [[push_constant]] int instance_output_first;
};

struct SmoothInstance {
  [[storage(13, read_write)]] float4 (&instance_fans)[];
  [[push_constant]] int2 fan_config;
};

/* One ordered pair of edges per face corner. The linked list stops at sharp boundaries. */
float3 instance_fan_normal(SmoothInstance &srt, int base, int head)
{
  float3 sum = float3(0.0f);
  for (int c = head; c >= 0;) {
    int4 fan = floatBitsToInt(srt.instance_fans[c]);
    float3 p = srt.instance_fans[base + c].xyz;
    float3 a = srt.instance_fans[base + fan.y].xyz - p;
    float3 b = srt.instance_fans[base + fan.z].xyz - p;
    float3 n = cross(a, b);
    float area = length(n);
    if (area > 0.0f) {
      sum += (n / area) * atan(area, dot(a, b));
    }
    c = fan.w;
  }
  return safe_normalize(sum) * float(srt.fan_config.y);
}

float3 instance_smooth_normal(SmoothInstance &srt, int corner, int base, float3 original)
{
  int head = floatBitsToInt(srt.instance_fans[corner].x);
  if (head < 0) {
    /* Flat face in a mixed mesh. Select the geometric normal in the fragment stage. */
    return float3(0.0f);
  }
  float3 src = instance_fan_normal(srt, srt.fan_config.x, head);
  float3 dst = instance_fan_normal(srt, base, head);
  if (dot(dst, dst) == 0.0f) {
    return original;
  }
  float denom = 1.0f + dot(src, dst);
  if (denom < 1e-5f || dot(src, src) == 0.0f) {
    return dst;
  }
  float3 axis = cross(src, dst);
  float3 delta = cross(axis, original);
  return safe_normalize(original + delta + cross(axis, delta) / denom);
}

[[vertex]] [[clip_control]] void geom_mesh(
    [[resource_table]] KernelGlobals &kg,
    [[resource_table]] const PipelineConstants &pipe,
    [[resource_table]] const Uniform &uni,
    [[instance_index]] const int inst_index,
    [[resource_table]] const draw::View &views,
    [[resource_table]] const draw::Model &models,
    [[resource_table]] const draw::Infos &infos,
    [[resource_table]] const draw::Resource &res_id,
    [[resource_table, condition(use_instance_output)]] const GeomInstanceOutput &instance_output,
    [[resource_table, condition(use_instance_smooth)]] SmoothInstance &smooth_data,
    [[resource_table, condition(use_material_frame_buffer)]] const MaterialFrameBufferResources &matbuf,
    [[resource_table, condition(use_material_frame_writer)]] MaterialFrameBufferVertexResources &matbuf_vert,
    [[resource_table, condition(is_shadow_pipe)]] const GeomShadow &shadow,
    [[resource_table, condition(use_clip_plane)]] const ClipPlane &clip_srt,
    [[resource_table, condition(use_velocity)]] const GeometryVelocity &geo_vel,
    [[in]] const GeomMeshVertIn &vert_in,
    [[out]] VertOutCommon &interp,
    [[out, condition(use_material_frame_buffer)]] VertOutMaterialFrameBuffer &matbuf_interp,
    [[out, condition(use_instance_output)]] VertOutInstanceOutput &instance_interp,
    [[out, condition(is_shadow_pipe)]] VertOutShadow &shadow_iface,
    [[out, condition(is_shadow_pipe)]] VertOutShadowClipping &shadow_clip,
    [[out, condition(use_clip_plane)]] VertOutClipPlane &clip_interp,
    [[out, condition(use_velocity)]] VertOutVelocity &motion,
    [[vertex_id]] const int vert_id,
    [[position]] float4 &out_position,
    [[viewport_index, condition(is_shadow_pipe &&use_multi_viewport)]] int &out_viewport)
{
  draw::ID id = res_id.get(inst_index);
  uint view_id = 0;
  uint resource_id = id.resource_id<1>();
  if (pipe.is_shadow_pipe) [[static_branch]] {
    view_id = id.view_id<64>();
    resource_id = id.resource_id<64>();
  }

  const ViewMatrices view = views.get(view_id);
  const ObjectMatrices obj = models.get(resource_id);

  if (pipe.is_shadow_pipe) [[static_branch]] {
    shadow_iface.shadow_view_id = int(view_id);
    if (pipe.use_multi_viewport) [[static_branch]] {
      out_viewport = int(shadow.render_view_buf[view_id].viewport_index);
    }
  }

  init_interface(interp, id.raw_id);

  interp.P = obj.point_object_to_world(vert_in.pos);
  interp.N = normalize(obj.normal_object_to_world(vert_in.nor));
  if (pipe.use_velocity) [[static_branch]] {
    float3 prv, nxt;
    geo_vel.local_position_deltas(vert_in.pos, vert_id, prv, nxt, resource_id);
    /* FIXME(fclem): Evaluating before displacement avoid displacement being treated as motion but
     * ignores motion from animated displacement. Supporting animated displacement motion vectors
     * would require evaluating the nodetree multiple time with different nodetree UBOs evaluated
     * at different times, but also with different attributes (maybe we could assume static
     * attribute at least). */
    geo_vel.vertex_velocity(
        prv, vert_in.pos, nxt, motion.prev, motion.next, resource_id, obj.model);
  }

  ObjectInfos ob_infos = infos.get(resource_id);
  /* Compute Original Coordinate (ORCO). */
  float3 lP_orco = vert_in.pos * ob_infos.orco_mul + ob_infos.orco_add;

  ShadingData sd = init_globals(pipe, uni, interp, view, true, float4(0));
  init_globals_mesh(interp, sd, float3(0.0f));
  if (pipe.use_instance_output) [[static_branch]] {
    instance_interp.index = inst_index - instance_output.instance_output_first;
    instance_interp.source_position = interp.P;
    sd.instance_output_index = instance_interp.index;
  }

  attrib_load(MeshVertex{vert_in.pos, to_float3x3(obj.model_inverse), lP_orco});

  if (pipe.use_instance_state) [[static_branch]] {
    if (kg.zone_state.instance_level > 0) {
      /* One point per instance. A Vertex read needs an explicit point index here. */
      nodetree_frame_buffer_vert(kg, sd);
      out_position = float4(0.0f, 0.0f, 0.0f, 1.0f);
      return;
    }
  }

  if (pipe.use_material_frame_buffer) [[static_branch]] {
    uint4 header = floatBitsToUint(matbuf.matbuf_read[0]);
    uint4 bases = floatBitsToUint(matbuf.matbuf_read[1]);
    if (vert_id >= 0 && uint(vert_id) < header.y) {
      uint2 corner = floatBitsToUint(matbuf.matbuf_read[bases.z + uint(vert_id)].xy);
      sd.matbuf_point_id = int(corner.x);
      sd.matbuf_owner = corner.y != 0u;
    }
    if (pipe.use_material_frame_writer) [[static_branch]] {
      sd.matbuf_evaluate = matbuf_vert.matbuf_evaluate != 0;
    }
    nodetree_frame_buffer_reads_vert(kg, sd);
    matbuf_interp.read_count = sd.matbuf_read_count;
    if (pipe.use_material_frame_writer) [[static_branch]] {
      if (sd.matbuf_evaluate && sd.matbuf_owner) {
        nodetree_frame_buffer_vert(kg, sd);
      }
    }
  }

  if (pipe.use_instance_smooth) [[static_branch]] {
    int stride = smooth_data.fan_config.x;
    int layer = sd.instance_output_index;
    int base = (2 + layer) * stride;
    if (smooth_data.fan_config.y == 0) {
      if (layer == 0) {
        smooth_data.instance_fans[stride + vert_id] = float4(interp.P, 1.0f);
      }
      interp.P += nodetree_displacement_vert(kg, sd);
      smooth_data.instance_fans[base + vert_id] = float4(interp.P, 1.0f);
    }
    else {
      interp.P = smooth_data.instance_fans[base + vert_id].xyz;
      interp.N = instance_smooth_normal(smooth_data, vert_id, base, interp.N);
    }
  }
  else {
    interp.P += nodetree_displacement_vert(kg, sd);
  }

  if (pipe.use_clip_plane) [[static_branch]] {
    clip_interp.clip_distance = dot(clip_srt.clip_plane.plane, float4(interp.P, 1.0f));
  }

  float3 vs_P = view.point_world_to_view(interp.P);

  if (pipe.is_shadow_pipe) [[static_branch]] {
    ShadowRenderView view = shadow.render_view_buf[view_id];
    shadow_clip.position = shadow_position_vector_get(vs_P, view);
    shadow_clip.vector = shadow_clip_vector_get(vs_P, view.clip_distance_inv);
  }

  out_position = reverse_z::transform(view.point_view_to_homogenous(vs_P));
}

}  // namespace eevee
