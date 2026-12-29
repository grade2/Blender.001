/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

namespace eevee::vertex_field {

struct Publish {
  [[storage(0, read)]] const float4 (&points_buf)[];
  [[storage(1, write)]] float4 (&published_buf)[];
  [[storage(2, write)]] float4 (&history_buf)[];
  [[storage(3, read_write)]] float4 (&partial_buf)[];
  /* Point count, source offset, current point offset. Negative offsets disable writes. */
  [[push_constant]] const int3 point_layout;
  /* Current statistics, history points, history statistics. */
  [[push_constant]] const int3 destinations;
  [[push_constant]] const int partial_count;
  [[shared]] float4 records[128];
};

/* Keep count as an integer bit pattern. Combining means avoids overflowing a float sum. */
float4 combine_records(float4 a, float4 b)
{
  uint ca = floatBitsToUint(a.w);
  uint cb = floatBitsToUint(b.w);
  if (ca == 0u) {
    return b;
  }
  if (cb == 0u) {
    return a;
  }
  float mean = mix(a.z, b.z, float(cb) / float(ca + cb));
  return float4(min(a.x, b.x), max(a.y, b.y), mean, uintBitsToFloat(ca + cb));
}

[[compute, local_size(128)]]
void publish([[resource_table]] Publish &srt,
             [[local_invocation_index]] const uint lane,
             [[work_group_id]] const uint3 group_id,
             [[num_work_groups]] const uint3 groups)
{
  bool reduce_values = srt.destinations.x >= 0 || srt.destinations.z >= 0;
  float4 acc = float4(0.0f);
  if (srt.partial_count > 0) {
    for (uint i = lane; i < uint(srt.partial_count); i += 128u) {
      acc = combine_records(acc, srt.partial_buf[i]);
    }
  }
  else {
    for (uint i = group_id.x * 128u + lane; i < uint(srt.point_layout.x); i += groups.x * 128u) {
      float4 v = srt.points_buf[uint(srt.point_layout.y) + i];
      if (any(isnan(v)) || any(isinf(v))) {
        v = float4(0.0f);
      }
      if (srt.point_layout.z >= 0) {
        srt.published_buf[uint(srt.point_layout.z) + i] = v;
      }
      if (srt.destinations.y >= 0) {
        srt.history_buf[uint(srt.destinations.y) + i] = v;
      }
      if (reduce_values && v.w != 0.0f) {
        acc = combine_records(acc, float4(v.xxx, uintBitsToFloat(1u)));
      }
    }
  }
  if (!reduce_values) {
    return;
  }
  srt.records[lane] = acc;
  for (uint stride = 64u; stride > 0u; stride >>= 1u) {
    barrier();
    if (lane < stride) {
      srt.records[lane] = combine_records(srt.records[lane], srt.records[lane + stride]);
    }
  }
  if (lane == 0u) {
    if (groups.x > 1u) {
      srt.partial_buf[group_id.x] = srt.records[0];
    }
    else {
      if (srt.destinations.x >= 0) {
        srt.published_buf[srt.destinations.x] = srt.records[0];
      }
      if (srt.destinations.z >= 0) {
        srt.history_buf[srt.destinations.z] = srt.records[0];
      }
    }
  }
}

}  // namespace eevee::vertex_field

PipelineCompute eevee_vertex_field_publish(eevee::vertex_field::publish);
