/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_math_base.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

namespace eevee::world_irradiance {

/* Four RGB coefficients followed by distance moments for +X, -X, +Y, -Y, +Z, -Z. */
static constexpr int CACHE_STRIDE = 10;

struct Query {
  [[storage(5, read)]] const int4 (&irradiance_cell_table)[];
  [[storage(12, read)]] const float4 (&irradiance_cache)[];
  /* x: cell spacing (zero disables the query), y: cell table mask. */
  [[storage(13, read)]] const float4 (&irradiance_params)[];
};

int lookup_cell([[resource_table]] const Query &query, int3 cell, uint mask)
{
  uint hash = uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u;
  uint slot = (hash ^ (hash >> 16u)) & mask;
  for (uint probe = 0u; probe <= mask; probe++) {
    int4 entry = query.irradiance_cell_table[slot];
    if (entry.w == 0 || all(equal(entry.xyz, cell))) {
      return entry.w - 1;
    }
    slot = (slot + 1u) & mask;
  }
  return -1;
}

float moment_visibility(float2 moments, float distance)
{
  /* The moments store distance in cell units. Bias the comparison for self-occlusion. */
  float excess = max(distance - moments.x - 0.05f, 0.0f);
  float variance = max(moments.y - square(moments.x), 1e-3f);
  float visibility = variance / (variance + square(excess));
  return visibility * visibility * visibility;
}

float cell_visibility([[resource_table]] const Query &query, int offset, float3 direction)
{
  float distance = length(direction);
  if (distance <= 0.05f) {
    return 1.0f;
  }

  /* Interpolate the three signed-axis visibilities instead of switching at bin boundaries. */
  float3 axis_weight = abs(direction);
  float visibility = 0.0f;
  for (int axis = 0; axis < 3; axis++) [[unroll]] {
    int bin = axis * 2 + int(direction[axis] < 0.0f);
    float2 moments = query.irradiance_cache[offset + 4 + bin].xy;
    visibility += moment_visibility(moments, distance) * axis_weight[axis];
  }
  return visibility / (axis_weight.x + axis_weight.y + axis_weight.z);
}

float3 sample([[resource_table]] const Query &query, float3 position, float3 normal)
{
  float2 params = query.irradiance_params[0].xy;
  if (!(params.x > 0.0f)) {
    return float3(0.0f);
  }
  float3 grid = position / params.x;
  if (any(greaterThan(abs(grid), float3(1000001.0f)))) {
    return float3(0.0f);
  }
  int3 base = int3(floor(grid));
  float3 fraction = fract(grid);
  uint mask = uint(params.y);
  normal = safe_normalize(normal);
  float3 irradiance = float3(0.0f);
  float coverage = 0.0f;
  float visible_weight = 0.0f;
  for (int corner = 0; corner < 8; corner++) {
    int3 delta = int3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
    float3 direction = fraction - float3(delta);
    float3 weights = 1.0f - abs(direction);
    float weight = weights.x * weights.y * weights.z;
    if (weight <= 0.0f) {
      continue;
    }
    int cell = lookup_cell(query, base + delta, mask);
    if (cell < 0) {
      continue;
    }
    int offset = cell * CACHE_STRIDE;
    coverage += weight;
    /* Reject probes behind the receiving surface. Test visibility toward a point
     * just off the surface to avoid treating the receiving wall as an occluder. */
    const float receiver_side = smoothstep(-0.03f, 0.05f, -dot(direction, normal));
    weight *= receiver_side * cell_visibility(query, offset, direction + normal * 0.08f);
    visible_weight += weight;
    irradiance += weight * (query.irradiance_cache[offset + 0].rgb +
                            query.irradiance_cache[offset + 1].rgb * normal.x +
                            query.irradiance_cache[offset + 2].rgb * normal.y +
                            query.irradiance_cache[offset + 3].rgb * normal.z);
  }
  /* Normalize visible probes while preserving sparse grid coverage. When every probe is
   * effectively occluded, cap the gain so a tiny visibility tail cannot light through a wall. */
  const float normalization = coverage / max(visible_weight, 0.1f * coverage + 1e-8f);
  return max(irradiance * normalization, float3(0.0f));
}

}  // namespace eevee::world_irradiance
