/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "draw_attribute_shader_shared.hh"
#include "draw_defines.hh"
#include "gpu_shader_compat.hh"

namespace draw::mesh {

struct CurvatureResources {
  [[storage(0, read)]] const StoredFloat3 (&positions)[];
  [[storage(1, read)]] const uint (&corner_verts)[];
  [[storage(2, read)]] const uint (&adjacency_offsets)[];
  [[storage(3, read)]] const StoredUint2 (&adjacency)[];
  [[storage(4, read)]] const uint (&face_offsets)[];
  [[storage(5, write)]] StoredFloat4 (&curvature)[];
  [[push_constant]] const int start;
  [[push_constant]] const int count;
};

[[compute, local_size(DRW_MESH_TO_CORNER_GROUP_SIZE)]]
void curvature_main([[resource_table]] CurvatureResources &srt,
                    [[global_invocation_id]] const uint3 global_id)
{
  if (global_id.x >= uint(srt.count)) {
    return;
  }
  const uint vertex = uint(srt.start) + global_id.x;
  const StoredFloat3 p_data = srt.positions[vertex];
  const float3 p = float3(p_data.x, p_data.y, p_data.z);
  float3 normal = float3(0.0f);
  float3 laplacian = float3(0.0f);
  float weight_sum = 0.0f;
  for (uint i = srt.adjacency_offsets[vertex]; i < srt.adjacency_offsets[vertex + 1u]; i++) {
    const StoredUint2 item = srt.adjacency[i];
    const uint corner = item.x;
    const uint face = item.y;
    const uint begin = srt.face_offsets[face];
    const uint end = srt.face_offsets[face + 1u];
    const uint prev = (corner == begin) ? end - 1u : corner - 1u;
    const uint next = (corner + 1u == end) ? begin : corner + 1u;
    const StoredFloat3 pp_data = srt.positions[srt.corner_verts[prev]];
    const float3 pp = float3(pp_data.x, pp_data.y, pp_data.z);
    const StoredFloat3 pn_data = srt.positions[srt.corner_verts[next]];
    const float3 pn = float3(pn_data.x, pn_data.y, pn_data.z);
    const float3 e0 = pp - p;
    const float3 e1 = pn - p;
    normal += cross(e1, e0);
    const float w0 = dot(e0, e0);
    const float w1 = dot(e1, e1);
    laplacian += e0 * w1 + e1 * w0;
    weight_sum += w0 + w1;
  }
  const float normal_length = length(normal);
  const float value = weight_sum > 0.0f && normal_length > 0.0f ?
                          dot(-laplacian, normal / normal_length) / weight_sum :
                          0.0f;
  srt.curvature[vertex] = as_data(float4(value, 0.0f, 0.0f, 0.0f));
}

PipelineCompute curvature(curvature_main);

}  // namespace draw::mesh
