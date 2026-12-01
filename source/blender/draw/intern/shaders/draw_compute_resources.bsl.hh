/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "draw_compute_shared.hh"
#include "draw_shader_shared.hh"
#include "gpu_shader_math_matrix.bsl.hh"

namespace draw {
struct ComputeResources {
  [[storage(0, read)]] ComputeInstance (&compute_records)[];
  [[storage(1, read)]] ComputeStreamHeader (&compute_headers)[];
  [[storage(2, read_write)]] ObjectMatrices (&matrix_buf)[];
  [[storage(3, read_write)]] ObjectBounds (&bounds_buf)[];
  [[storage(4, read_write)]] ObjectInfos (&infos_buf)[];
  [[push_constant]] int output_stream;
  [[push_constant]] int geometry_id;
  [[push_constant]] int negative;
  [[push_constant]] int resource_start;
  [[push_constant]] int resource_capacity;
  [[push_constant]] float3 bounds_min;
  [[push_constant]] float3 bounds_max;
  [[push_constant]] float normal_offset;
};

[[compute, local_size(1)]] void compute_resources_main([[resource_table]] ComputeResources &srt)
{
  ComputeStreamHeader header = srt.compute_headers[srt.output_stream];
  uint count = 0u;
  for (uint i = 0u; i < header.count; i++) {
    ComputeInstance item = srt.compute_records[header.offset + i];
    float determinant = dot(item.transform[0].xyz,
                            cross(item.transform[1].xyz, item.transform[2].xyz));
    if (item.geometry.x != uint(srt.geometry_id) || (determinant < 0.0f) != (srt.negative != 0) ||
        abs(determinant) < 1e-20f)
    {
      continue;
    }
    if (count >= uint(srt.resource_capacity)) {
      break;
    }
    uint resource_index = uint(srt.resource_start) + count++;
    ObjectMatrices matrices;
    matrices.model = item.transform;
    matrices.model_inverse = inverse(item.transform);
    srt.matrix_buf[resource_index] = matrices;
    ObjectInfos info = srt.infos_buf[item.identity.z];
    info.flag = eObjectInfoFlag((uint(info.flag) & ~uint(OBJECT_NEGATIVE_SCALE)) |
                                ((srt.negative != 0) ? uint(OBJECT_NEGATIVE_SCALE) : 0u));
    info.random = float(item.identity.x) * (1.0f / 4294967295.0f);
    info.shadow_terminator_normal_offset = srt.normal_offset *
                                           max(length(item.transform[0].xyz),
                                               max(length(item.transform[1].xyz),
                                                   length(item.transform[2].xyz)));
    srt.infos_buf[resource_index] = info;
    ObjectBounds bounds;
    bounds.bounding_corners[0] = float4(srt.bounds_min, 0.0f);
    bounds.bounding_corners[1] = float4(srt.bounds_max.x, srt.bounds_min.yz, 0.0f);
    bounds.bounding_corners[2] = float4(
        srt.bounds_min.x, srt.bounds_max.y, srt.bounds_min.z, 0.0f);
    bounds.bounding_corners[3] = float4(srt.bounds_min.xy, srt.bounds_max.z, 0.0f);
    bounds.bounding_sphere = float4(0.0f);
    srt.bounds_buf[resource_index] = bounds;
  }
  /* Unused capacity remains disabled. Clear every frame, including instances deleted on GPU. */
  for (uint i = count; i < uint(srt.resource_capacity); i++) {
    srt.bounds_buf[uint(srt.resource_start) + i].bounding_sphere.w = -3.0f;
  }
}
PipelineCompute compute_resources(compute_resources_main);

struct ComputeDisabledVisibility {
  [[storage(0, read)]] ObjectBounds (&bounds_buf)[];
  [[storage(1, read_write)]] uint (&visibility_buf)[];
  [[push_constant]] int resource_len;
  [[push_constant]] int visibility_word_per_draw;
};
[[compute, local_size(64)]] void compute_disabled_visibility_main(
    [[resource_table]] ComputeDisabledVisibility &srt,
    [[global_invocation_id]] const uint3 global_id)
{
  uint id = global_id.x;
  if (id >= uint(srt.resource_len) || srt.bounds_buf[id].bounding_sphere.w != -3.0f) {
    return;
  }
  if (srt.visibility_word_per_draw == 0) {
    atomicAnd(srt.visibility_buf[id / 32u], ~(1u << (id % 32u)));
  }
  else {
    for (uint word = 0u; word < uint(srt.visibility_word_per_draw); word++) {
      srt.visibility_buf[id * uint(srt.visibility_word_per_draw) + word] = 0u;
    }
  }
}
PipelineCompute compute_disabled_visibility(compute_disabled_visibility_main);
}  // namespace draw
