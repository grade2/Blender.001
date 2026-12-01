/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "draw_compute_shared.hh"

namespace draw {
struct ComputeBuckets {
  [[storage(0, read)]] ComputeInstance (&compute_records)[];
  [[storage(1, read)]] ComputeStreamHeader (&compute_headers)[];
  [[storage(2, read)]] ComputeGeometryDraw (&compute_geometry_draws)[];
  [[storage(3, write)]] ComputeInstance (&compute_bucket_records)[];
  [[storage(4, write)]] ComputeIndirectCommand (&compute_bucket_commands)[];
  [[push_constant]] int final_stream;
  [[push_constant]] int geometry_count;
};
[[compute, local_size(1)]] void compute_buckets_main([[resource_table]] ComputeBuckets &srt)
{
  ComputeStreamHeader src = srt.compute_headers[srt.final_stream];
  uint output_index = 0u;
  for (int g = 0; g < srt.geometry_count; g++) {
    ComputeGeometryDraw geometry = srt.compute_geometry_draws[g];
    for (int sign = 0; sign < 2; sign++) {
      uint start = output_index;
      for (uint i = 0u; i < src.count; i++) {
        ComputeInstance item = srt.compute_records[src.offset + i];
        float3 a = item.transform[0].xyz;
        float3 b = item.transform[1].xyz;
        float3 c = item.transform[2].xyz;
        bool negative = dot(a, cross(b, c)) < 0.0f;
        if (item.geometry.x == geometry.geometry_id && negative == (sign == 1)) {
          srt.compute_bucket_records[output_index++] = item;
        }
      }
      ComputeIndirectCommand cmd;
      cmd.index_count = geometry.index_count;
      cmd.instance_count = output_index - start;
      cmd.first_index = geometry.first_index;
      cmd.base_vertex = geometry.base_vertex;
      cmd.first_instance = start;
      cmd.pad0 = cmd.pad1 = cmd.pad2 = 0u;
      srt.compute_bucket_commands[g * 2 + sign] = cmd;
    }
  }
}
PipelineCompute compute_buckets(compute_buckets_main);
}  // namespace draw
