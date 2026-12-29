/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

namespace eevee::skinning {

struct ShapeResources {
  [[storage(0, read)]] const uint (&shape_records)[];
  [[storage(1, read)]] const float (&shape_sliders)[];
  [[storage(2, write)]] float4 (&shape_positions)[];
  [[push_constant]] const int vertex_count;
};

[[compute, local_size(128)]]
void blend_shapes([[resource_table]] ShapeResources &srt,
                  [[global_invocation_id]] const uint3 tid,
                  [[num_work_groups]] const uint3 groups)
{
  for (uint i = tid.x; i < uint(srt.vertex_count); i += groups.x * 128u) {
    uint h = 7u * i;
    float3 p = uintBitsToFloat(uint3(srt.shape_records[h], srt.shape_records[h + 1u],
                                    srt.shape_records[h + 2u]));
    uint end = srt.shape_records[h + 4u];
    for (uint j = srt.shape_records[h + 3u]; j < end; j += 4u) {
      float w = srt.shape_sliders[srt.shape_records[j]];
      p += w * uintBitsToFloat(uint3(srt.shape_records[j + 1u], srt.shape_records[j + 2u],
                                    srt.shape_records[j + 3u]));
    }
    srt.shape_positions[i] = float4(p, 1.0f);
  }
}

struct Resources {
  [[storage(0, read)]] const uint (&skin_weights)[];
  [[storage(1, read)]] const float4 (&skin_rows)[];
  [[storage(2, read)]] const uint (&skin_source)[];
  [[storage(3, write)]] uint (&skin_result)[];
  [[storage(4, read)]] const uint (&shape_records)[];
  [[storage(5, read)]] const float4 (&shape_positions)[];
  [[storage(6, read)]] const uint4 (&shape_fans)[];
  /* Absolute mode: 1 flat, 2 smooth. Negative modes reconstruct UV tangents. */
  [[push_constant]] const int shape_mode;
  /* Surface corner count, total number of entries, words per entry (3 = position). */
  [[push_constant]] const int3 skin_layout;
};

float3 unpack_direction(uint a, uint b, bool hq)
{
  if (hq) {
    return float3(int(a << 16u) >> 16, int(a) >> 16, int(b << 16u) >> 16) / 32767.0f;
  }
  return float3(int(a << 22u) >> 22, int(a << 12u) >> 22, int(a << 2u) >> 22) / 511.0f;
}

uint2 pack_direction(float3 sum, float3 source, uint a, uint b, bool hq)
{
  float3 dir = dot(sum, sum) > 1e-20f ? normalize(sum) : source;
  uint3 n = uint3(int3(round(dir * (hq ? 32767.0f : 511.0f))));
  /* Keep the original tangent handedness and normal flags. */
  if (hq) {
    return uint2((n.x & 65535u) | (n.y << 16u), (n.z & 65535u) | (b & 0xffff0000u));
  }
  return uint2((n.x & 1023u) | ((n.y & 1023u) << 10u) | ((n.z & 1023u) << 20u) | (a & 0xc0000000u),
               0u);
}

[[compute, local_size(128)]]
void deform([[resource_table]] Resources &srt,
            [[global_invocation_id]] const uint3 tid,
            [[num_work_groups]] const uint3 groups)
{
  uint stride = uint(srt.skin_layout.z);
  bool position = stride == 3u;
  bool hq = stride == 2u;
  for (uint i = tid.x; i < uint(srt.skin_layout.y); i += groups.x * 128u) {
    uint corner = i % uint(srt.skin_layout.x);
    uint range = srt.skin_weights[corner];
    uint begin = srt.skin_weights[range];
    uint end = srt.skin_weights[range + 1u];
    uint offset = i * stride;
    uint a = srt.skin_source[offset];
    uint b = stride > 1u ? srt.skin_source[offset + 1u] : 0u;
    float3 source = unpack_direction(a, b, hq);
    if (position) {
      source = uintBitsToFloat(uint3(a, b, srt.skin_source[offset + 2u]));
    }
    if (srt.shape_mode != 0) {
      uint vertex = range - uint(srt.skin_layout.x);
      float3 point = srt.shape_positions[vertex].xyz;
      if (position) {
        source = point;
      }
      else {
        bool smooth_normal = abs(srt.shape_mode) == 2;
        uint first = smooth_normal ? srt.shape_records[7u * vertex + 5u] : corner;
        uint last = smooth_normal ? srt.shape_records[7u * vertex + 6u] : corner + 1u;
        float3 normal_sum = float3(0.0f);
        for (uint j = first; j < last; j++) {
          uint c = smooth_normal ? srt.shape_records[j] : j;
          uint next = c % 3u == 2u ? c - 2u : c + 1u;
          uint prev = c % 3u == 0u ? c + 2u : c - 1u;
          uint x = srt.skin_weights[next] - uint(srt.skin_layout.x);
          uint y = srt.skin_weights[prev] - uint(srt.skin_layout.x);
          float3 u = srt.shape_positions[x].xyz - point;
          float3 w = srt.shape_positions[y].xyz - point;
          float3 n = cross(u, w);
          if (dot(n, n) > 1e-20f) {
            float angle = smooth_normal ? acos(clamp(dot(normalize(u), normalize(w)), -1.0f, 1.0f)) : 1.0f;
            normal_sum += normalize(n) * angle;
          }
        }
        if (dot(normal_sum, normal_sum) > 1e-20f) {
          float3 normal = normalize(normal_sum);
          if (srt.shape_mode > 0) {
            source = normal;
          }
          else {
            /* Match the triangle MikkTSpace projection and angle weighting. Keep the
             * packed rest handedness, determined solely by UV orientation. */
            float3 tangent_sum = float3(0.0f);
            uint fan = srt.shape_fans[corner].z;
            for (uint j = first; j < last; j++) {
              uint c = smooth_normal ? srt.shape_records[j] : j;
              uint4 coeff = srt.shape_fans[c];
              if (coeff.z != fan) {
                continue;
              }
              uint next = c % 3u == 2u ? c - 2u : c + 1u;
              uint prev = c % 3u == 0u ? c + 2u : c - 1u;
              uint x = srt.skin_weights[next] - uint(srt.skin_layout.x);
              uint y = srt.skin_weights[prev] - uint(srt.skin_layout.x);
              float3 u = srt.shape_positions[x].xyz - point;
              float3 w = srt.shape_positions[y].xyz - point;
              u -= normal * dot(normal, u);
              w -= normal * dot(normal, w);
              float3 t = uintBitsToFloat(coeff.x) * u + uintBitsToFloat(coeff.y) * w;
              if (dot(t, t) > 1e-20f && dot(u, u) > 1e-20f && dot(w, w) > 1e-20f) {
                float angle = acos(clamp(dot(normalize(u), normalize(w)), -1.0f, 1.0f));
                tangent_sum += normalize(t) * angle;
              }
            }
            if (dot(tangent_sum, tangent_sum) > 1e-20f) {
              source = normalize(tangent_sum);
            }
          }
        }
      }
    }
    float4 v = float4(source, position ? 1.0f : 0.0f);
    float3 sum = float3(0.0f);
    float total = 0.0f;
    for (uint j = begin; j < end; j += 2u) {
      uint first = srt.skin_weights[j] * 3u;
      float weight = uintBitsToFloat(srt.skin_weights[j + 1u]);
      sum += weight * float3(dot(srt.skin_rows[first], v),
                             dot(srt.skin_rows[first + 1u], v),
                             dot(srt.skin_rows[first + 2u], v));
      total += weight;
    }
    if (total <= 0.0001f && srt.shape_mode != 0) {
      sum = source;
      total = 1.0f;
    }
    if (total <= 0.0001f) {
      for (uint k = 0u; k < stride; k++) {
        srt.skin_result[offset + k] = srt.skin_source[offset + k];
      }
      continue;
    }
    if (position) {
      uint3 p = floatBitsToUint(sum / total);
      srt.skin_result[offset] = p.x;
      srt.skin_result[offset + 1u] = p.y;
      srt.skin_result[offset + 2u] = p.z;
    }
    else {
      uint2 bits = pack_direction(sum, source, a, b, hq);
      srt.skin_result[offset] = bits.x;
      if (hq) {
        srt.skin_result[offset + 1u] = bits.y;
      }
    }
  }
}

/* One normal and one tangent per corner, both with the same precision. */
struct SurfaceResources {
  [[storage(0, read)]] const uint (&skin_weights)[];
  [[storage(1, read)]] const float4 (&skin_rows)[];
  [[storage(2, read)]] const uint (&pos_in)[];
  [[storage(3, write)]] uint (&pos_out)[];
  [[storage(4, read)]] const uint (&nor_in)[];
  [[storage(5, write)]] uint (&nor_out)[];
  [[storage(6, read)]] const uint (&tan_in)[];
  [[storage(7, write)]] uint (&tan_out)[];
  [[push_constant]] const int2 surface_layout;
};

[[compute, local_size(128)]]
void deform_surface([[resource_table]] SurfaceResources &srt,
                    [[global_invocation_id]] const uint3 tid,
                    [[num_work_groups]] const uint3 groups)
{
  bool hq = srt.surface_layout.y == 2;
  for (uint i = tid.x; i < uint(srt.surface_layout.x); i += groups.x * 128u) {
    uint range = srt.skin_weights[i];
    uint begin = srt.skin_weights[range];
    uint end = srt.skin_weights[range + 1u];
    uint p = i * 3u;
    uint d = i * uint(srt.surface_layout.y);
    uint3 pos = uint3(srt.pos_in[p], srt.pos_in[p + 1u], srt.pos_in[p + 2u]);
    uint2 nor = uint2(srt.nor_in[d], hq ? srt.nor_in[d + 1u] : 0u);
    uint2 tan_bits = uint2(srt.tan_in[d], hq ? srt.tan_in[d + 1u] : 0u);
    float4 v = float4(uintBitsToFloat(pos), 1.0f);
    float4 n = float4(unpack_direction(nor.x, nor.y, hq), 0.0f);
    float4 t = float4(unpack_direction(tan_bits.x, tan_bits.y, hq), 0.0f);
    float3 pos_sum = float3(0.0f);
    float3 nor_sum = float3(0.0f);
    float3 tan_sum = float3(0.0f);
    float total = 0.0f;
    for (uint j = begin; j < end; j += 2u) {
      uint first = srt.skin_weights[j] * 3u;
      float weight = uintBitsToFloat(srt.skin_weights[j + 1u]);
      float4 x = srt.skin_rows[first];
      float4 y = srt.skin_rows[first + 1u];
      float4 z = srt.skin_rows[first + 2u];
      pos_sum += weight * float3(dot(x, v), dot(y, v), dot(z, v));
      nor_sum += weight * float3(dot(x, n), dot(y, n), dot(z, n));
      tan_sum += weight * float3(dot(x, t), dot(y, t), dot(z, t));
      total += weight;
    }
    if (total > 0.0001f) {
      pos = floatBitsToUint(pos_sum / total);
      nor = pack_direction(nor_sum, n.xyz, nor.x, nor.y, hq);
      tan_bits = pack_direction(tan_sum, t.xyz, tan_bits.x, tan_bits.y, hq);
    }
    srt.pos_out[p] = pos.x;
    srt.pos_out[p + 1u] = pos.y;
    srt.pos_out[p + 2u] = pos.z;
    srt.nor_out[d] = nor.x;
    srt.tan_out[d] = tan_bits.x;
    if (hq) {
      srt.nor_out[d + 1u] = nor.y;
      srt.tan_out[d + 1u] = tan_bits.y;
    }
  }
}

}  // namespace eevee::skinning

PipelineCompute eevee_shape_key(eevee::skinning::blend_shapes);
PipelineCompute eevee_skinning(eevee::skinning::deform);
PipelineCompute eevee_skinning_surface(eevee::skinning::deform_surface);
