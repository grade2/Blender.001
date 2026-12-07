/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "draw_view.bsl.hh"
#include "eevee_gbuffer_read.bsl.hh"
#include "eevee_hiz.bsl.hh"
#include "eevee_ltc_lib.bsl.hh"
#include "eevee_world_irradiance_query.bsl.hh"
#include "gpu_shader_fullscreen.bsl.hh"

namespace eevee::world_irradiance {

struct Update {
  [[storage(0, read)]] const float4 (&cell_pos)[];
  [[storage(1, read)]] const float4 (&hit_surfaces)[];
  [[storage(2, read_write)]] float4 (&cache_out)[];
  [[storage(3, read)]] const int (&instance_offsets)[];
  [[storage(4, read)]] const float4 (&hit_uvs)[];
  [[storage(5, read)]] const uint4 (&image_meta)[];
  [[storage(6, read)]] const float4 (&image_pixels)[];
  /* Five float4s per light: position (direction for Sun) and shadow flag, RGB and kind,
   * local Z and spot cutoff, local X and spot blend, local Y and squared softening radius. */
  [[storage(7, read)]] const float4 (&sun_data)[];
  [[push_constant]] int sun_count;
  [[push_constant]] int seed;
  [[push_constant]] float history_weight;
  [[acceleration_structure(0)]] const accelerationStructure scene_as;
  [[push_constant]] int cell_count;
  [[push_constant]] float spacing;
};

float3 hit_color([[resource_table]] Update &srt, uint primitive, float4 color, float2 bary)
{
  if (color.w == 0.0f) {
    return color.rgb;
  }
  const uint4 meta = srt.image_meta[uint(color.w) - 1u];
  const uint uv_index = (uint(srt.hit_surfaces[primitive * 3u + 2u].w) - 1u) * 2u;
  const float4 uv01 = srt.hit_uvs[uv_index];
  const float2 uv2 = srt.hit_uvs[uv_index + 1u].xy;
  const float2 uv = uv01.xy * (1.0f - bary.x - bary.y) + uv01.zw * bary.x + uv2 * bary.y;
  const int2 size = int2(meta.yz);
  const float2 texel = fract(uv) * float2(size) - 0.5f;
  const int2 lower = int2(floor(texel));
  const int2 a = (lower + size) % size;
  const int2 b = (lower + 1 + size) % size;
  const float2 weight = fract(texel);
  const uint row_a = meta.x + uint(a.y) * meta.y;
  const uint row_b = meta.x + uint(b.y) * meta.y;
  return mix(mix(srt.image_pixels[row_a + uint(a.x)].rgb,
                 srt.image_pixels[row_a + uint(b.x)].rgb, weight.x),
             mix(srt.image_pixels[row_b + uint(a.x)].rgb,
                 srt.image_pixels[row_b + uint(b.x)].rgb, weight.x), weight.y) * color.rgb;
}

/* Clip a rectangular patch to the receiving hemisphere before integrating its form factor. */
float rectangle_form_factor(float3 center, float3 x, float3 y, float3 normal)
{
  float3 corners[4] = {center - x - y, center + x - y, center + x + y, center - x + y};
  float3 clipped[6];
  int count = 0;
  for (int i = 0; i < 4; i++) {
    const float3 a = corners[i];
    const float3 b = corners[(i + 1) % 4];
    const float da = dot(normal, a);
    const float db = dot(normal, b);
    if (da > 0.0f) {
      clipped[count++] = normalize(a);
    }
    if ((da > 0.0f) != (db > 0.0f)) {
      const float3 v = mix(a, b, da / (da - db));
      clipped[count++] = dot(v, v) > 0.0f ? normalize(v) : float3(0.0f);
    }
  }
  float3 integral = float3(0.0f);
  for (int i = 0; i < count; i++) {
    integral += eevee::ltc::detail::edge_integral_vec(clipped[i], clipped[(i + 1) % count]);
  }
  return abs(dot(normal, integral));
}

float3 sun_bounce([[resource_table]] Update &srt, float3 position, float3 normal)
{
  float3 radiance = float3(0.0f);
  const float epsilon = srt.spacing * 0.001f;
  const float3 origin = position + normal * epsilon;
  for (int index = 0; index < srt.sun_count; index++) {
    const int offset = index * 5;
    const float4 light = srt.sun_data[offset];
    const float4 energy = srt.sun_data[offset + 1];
    const bool is_sun = energy.w == 0.0f;
    const bool is_spot = energy.w == 2.0f;
    const bool is_area = energy.w >= 3.0f;
    const bool is_rectangle = energy.w == 3.0f;
    const int sample_count = is_area ? 4 : 1;
    for (int sample_index = 0; sample_index < sample_count; sample_index++) {
      float3 direction = light.xyz;
      float3 ray_direction = direction;
      float ray_max = FLT_MAX;
      float attenuation = 1.0f;
      float rectangle_weight = 0.0f;
      if (!is_sun) {
        float3 target = light.xyz;
        const float4 axis_y = srt.sun_data[offset + 4];
        if (is_area) {
          /* Equal-weight quadrature matching the second moments of a rectangle or ellipse. */
          const float u = (sample_index % 2 == 0) ? -0.5f : 0.5f;
          const float v = (sample_index < 2) ? -0.5f : 0.5f;
          const float3 x = srt.sun_data[offset + 3].xyz;
          target += u * x + v * axis_y.xyz;
          if (is_rectangle) {
            const float area = 4.0f * length(cross(x, axis_y.xyz));
            rectangle_weight = rectangle_form_factor(
                target - position, x * 0.5f, axis_y.xyz * 0.5f, normal) / area;
          }
        }
        const float3 delta = target - position;
        const float distance_squared = dot(delta, delta);
        if (distance_squared <= epsilon * epsilon) {
          continue;
        }
        direction = delta * inversesqrt(distance_squared);
        attenuation /= max(distance_squared, axis_y.w) * float(sample_count);
        if (is_spot || is_area) {
          const float4 axis_z = srt.sun_data[offset + 2];
          const float forward = dot(direction, axis_z.xyz);
          if (forward <= 0.0f) {
            continue;
          }
          if (is_spot) {
            const float4 axis_x = srt.sun_data[offset + 3];
            const float2 xy = float2(dot(direction, axis_x.xyz), dot(direction, axis_y.xyz));
            const float cone_cosine = forward * inversesqrt(dot(xy, xy) + forward * forward);
            if (cone_cosine <= axis_z.w) {
              continue;
            }
            if (axis_x.w > 0.0f) {
              attenuation *= smoothstep(0.0f, 1.0f, (cone_cosine - axis_z.w) / axis_x.w);
            }
          }
          else {
            attenuation *= forward;
          }
        }
        const float3 ray_delta = target - origin;
        const float ray_distance = length(ray_delta);
        if (ray_distance > 2.0f * epsilon) {
          ray_direction = ray_delta / ray_distance;
        }
        ray_max = ray_distance - epsilon;
      }
      const float cosine = dot(normal, direction);
      if (is_rectangle ? rectangle_weight <= 0.0f : cosine <= 0.0f) {
        continue;
      }
      const float3 contribution = energy.rgb *
                                  (is_rectangle ? rectangle_weight :
                                                  cosine * 0.3183098862f * attenuation);
      if (light.w == 0.0f || ray_max <= epsilon) {
        radiance += contribution;
        continue;
      }
      rayQuery visibility;
      rayQueryInitialize(visibility, srt.scene_as,
                         gpu_RayFlagsOpaque | gpu_RayFlagsTerminateOnFirstHit,
                         0xFF, origin, epsilon, ray_direction, ray_max);
      while (rayQueryProceed(visibility)) {
      }
      if (rayQueryGetIntersectionType(visibility, true) != gpu_RayQueryCommittedIntersectionTriangle) {
        radiance += contribution;
      }
    }
  }
  return radiance;
}

uint irradiance_hash(uint x)
{
  x ^= x >> 16u;
  x *= 0x7feb352du;
  x ^= x >> 15u;
  x *= 0x846ca68bu;
  return x ^ (x >> 16u);
}

float random_unit(uint x)
{
  return float(irradiance_hash(x) >> 8u) * (1.0f / 16777216.0f);
}

[[compute, local_size(32, 1, 1)]]
void update([[resource_table]] Update &srt, [[global_invocation_id]] const uint3 global_id)
{
  int cell = int(global_id.x);
  if (cell >= srt.cell_count) {
    return;
  }

  constexpr int sample_count = 64;
  constexpr float golden_angle = 2.39996323f;
  float3 origin = srt.cell_pos[cell].xyz;
  const int3 grid = int3(round(origin / srt.spacing));
  const uint noise = irradiance_hash(uint(srt.seed) ^ uint(grid.x) * 73856093u ^
                                     uint(grid.y) * 19349663u ^ uint(grid.z) * 83492791u);
  const float azimuth_offset = random_unit(noise) * 6.283185307f;
  const float axis_z = random_unit(noise + 1u) * 2.0f - 1.0f;
  const float axis_r = sqrt(max(0.0f, 1.0f - axis_z * axis_z));
  const float3 axis = float3(axis_r * cos(azimuth_offset), axis_r * sin(azimuth_offset), axis_z);
  const float rotation_angle = random_unit(noise + 2u) * 6.283185307f;
  const float cs = cos(rotation_angle);
  const float sn = sin(rotation_angle);
  float3 moments[6];
  for (int bin = 0; bin < 6; bin++) {
    moments[bin] = float3(0.0f);
  }
  float3 sum = float3(0.0f);
  float3 sum_x = float3(0.0f);
  float3 sum_y = float3(0.0f);
  float3 sum_z = float3(0.0f);
  for (int i = 0; i < sample_count; i++) {
    /* Pair each direction with its opposite so constant radiance has no linear moment. */
    int pair = i / 2;
    float z = 1.0f - (float(pair) + 0.5f) * (2.0f / float(sample_count));
    float r = sqrt(max(0.0f, 1.0f - z * z));
    float angle = float(pair) * golden_angle;
    float3 direction = float3(r * cos(angle), r * sin(angle), z);
    direction *= (i % 2 == 0) ? 1.0f : -1.0f;

    if (srt.seed != 0) {
      direction = direction * cs + cross(axis, direction) * sn +
                  axis * dot(axis, direction) * (1.0f - cs);
    }
    rayQuery query;
    rayQueryInitialize(query,
                       srt.scene_as,
                       gpu_RayFlagsOpaque,
                       0xFF,
                       origin,
                       srt.spacing * 0.001f,
                       direction,
                       FLT_MAX);
    while (rayQueryProceed(query)) {
    }
    const bool hit_geometry = rayQueryGetIntersectionType(query, true) ==
                              gpu_RayQueryCommittedIntersectionTriangle;
    const float distance = hit_geometry && srt.seed != 0 ?
                               min(rayQueryGetIntersectionT(query, true) / srt.spacing, 2.0f) :
                               2.0f;
    for (int a = 0; a < 3; a++) {
      const int bin = a * 2 + int(direction[a] < 0.0f);
      const float w = abs(direction[a]);
      moments[bin] += float3(distance, distance * distance, 1.0f) * w * w * w * w;
    }
    if (!hit_geometry) {
      continue;
    }
    /* On Vulkan the instance ID is the index in the TLAS instance array. */
    uint instance = rayQueryGetIntersectionInstanceId(query, true);
    uint primitive = rayQueryGetIntersectionPrimitiveIndex(query, true);
    const uint triangle = uint(srt.instance_offsets[instance]) + primitive;
    const uint record = triangle * 3u;
    const float2 bary = rayQueryGetIntersectionBarycentrics(query, true);
    float3 emission = clamp(hit_color(srt, triangle, srt.hit_surfaces[record], bary),
                            float3(0.0f), float3(65504.0f));
    const float3 diffuse = clamp(hit_color(srt, triangle, srt.hit_surfaces[record + 1u], bary),
                                 float3(0.0f), float3(1.0f));
    if (any(greaterThan(diffuse, float3(0.0f)))) {
      const float4x3 world_to_object = rayQueryGetIntersectionWorldToObject(query, true);
      const float3x3 normal_matrix = transpose(
          float3x3(world_to_object[0], world_to_object[1], world_to_object[2]));
      float3 normal = normal_matrix * srt.hit_surfaces[record + 2u].xyz;
      if (dot(normal, normal) > 0.0f) {
        normal = normalize(normal);
        normal *= dot(normal, direction) < 0.0f ? 1.0f : -1.0f;
        const float3 tangent = normalize(cross(abs(normal.z) < 0.9f ? float3(0, 0, 1) :
                                                                    float3(1, 0, 0), normal));
        const float3 bitangent = cross(normal, tangent);
        const float3 hit = origin + direction * rayQueryGetIntersectionT(query, true);
        constexpr int bounce_samples = 8;
        float3 bounce = float3(0.0f);
        for (int j = 0; j < bounce_samples; j++) {
          const float disk_r2 = (float(j) + 0.5f) / float(bounce_samples);
          const float azimuth = float(i * bounce_samples + j) * golden_angle +
                                (srt.seed != 0 ? azimuth_offset : 0.0f);
          const float3 bounce_dir = sqrt(disk_r2) * (cos(azimuth) * tangent +
                                                   sin(azimuth) * bitangent) +
                                    sqrt(1.0f - disk_r2) * normal;
          rayQuery secondary;
          rayQueryInitialize(secondary,
                             srt.scene_as,
                             gpu_RayFlagsOpaque,
                             0xFF,
                             hit + normal * (srt.spacing * 0.001f),
                             srt.spacing * 0.001f,
                             bounce_dir,
                             FLT_MAX);
          while (rayQueryProceed(secondary)) {
          }
          if (rayQueryGetIntersectionType(secondary, true) == gpu_RayQueryCommittedIntersectionTriangle) {
            const uint emitter = rayQueryGetIntersectionInstanceId(secondary, true);
            const uint emitter_primitive = rayQueryGetIntersectionPrimitiveIndex(secondary, true);
            const uint emitter_triangle = uint(srt.instance_offsets[emitter]) + emitter_primitive;
            bounce += clamp(hit_color(srt, emitter_triangle, srt.hit_surfaces[emitter_triangle * 3u],
                                      rayQueryGetIntersectionBarycentrics(secondary, true)),
                            float3(0.0f), float3(65504.0f));
          }
        }
        emission += diffuse * (bounce / float(bounce_samples) + sun_bounce(srt, hit, normal));
      }
    }
    sum += emission;
    sum_x += emission * direction.x;
    sum_y += emission * direction.y;
    sum_z += emission * direction.z;
  }

  /* First-order cosine-convolved radiance divided by pi:
   * constant = mean(L), linear = 2 * mean(L * direction). */
  constexpr float inv_sample_count = 1.0f / float(sample_count);
  const int offset = cell * CACHE_STRIDE;
  float4 records[CACHE_STRIDE];
  records[0] = float4(sum * inv_sample_count, 0.0f);
  records[1] = float4(sum_x * (2.0f * inv_sample_count), 0.0f);
  records[2] = float4(sum_y * (2.0f * inv_sample_count), 0.0f);
  records[3] = float4(sum_z * (2.0f * inv_sample_count), 0.0f);
  for (int bin = 0; bin < 6; bin++) {
    records[4 + bin] = float4(moments[bin].xy / max(moments[bin].z, 1e-8f), 0.0f, 0.0f);
  }
  for (int i = 0; i < CACHE_STRIDE; i++) {
    float4 result = records[i];
    if (srt.history_weight > 0.0f) {
      result = mix(result, srt.cache_out[offset + i], srt.history_weight);
    }
    srt.cache_out[offset + i] = result;
  }
}

struct FragOut {
  [[frag_color(0)]] float4 radiance;
};

[[vertex]] void vert([[vertex_id]] const int vertex_id, [[position]] float4 &out_position)
{
  fullscreen_vertex(vertex_id, out_position);
}

[[fragment]]
void resolve([[resource_table]] const Query &srt,
             [[resource_table]] const draw::View &views,
             [[resource_table]] const HiZ &hiz,
             [[resource_table]] const ::gbuffer::Reader &reader,
             [[frag_coord]] const float4 frag_coord,
             [[out]] FragOut &frag_out)
{
  frag_out.radiance = float4(0.0f);
  int2 texel = int2(frag_coord.xy);
  float depth = texelFetch(hiz.hiz_tx, texel, 0).r;
  if (depth >= 1.0f) {
    return;
  }

  ::gbuffer::Layers gbuf = reader.read_layers(texel);
  if (gbuf.header.closure_len() == 0) {
    return;
  }
  float2 extent = float2(textureSize(reader.gbuf_header_tx, 0).xy);
  float2 uv = frag_coord.xy / extent;
  ViewMatrices view = views.get(0);
  float3 position = view.point_screen_to_world(float3(uv, depth));

  float3 radiance = float3(0.0f);
  for (int i = 0; i < 3; i++) [[unroll]] {
    if (i < gbuf.header.closure_len()) {
      BsdfClosure cl = gbuf.layer[i];
      if (cl.type == CLOSURE_BSDF_DIFFUSE_ID || cl.type == CLOSURE_BSDF_OREN_NAYAR_ID) {
        radiance += sample(srt, position, cl.N) * cl.color;
      }
    }
  }
  frag_out.radiance = float4(radiance, 0.0f);
}

}  // namespace eevee::world_irradiance

PipelineCompute eevee_world_irradiance_update(eevee::world_irradiance::update);
PipelineGraphic eevee_world_irradiance_resolve(eevee::world_irradiance::vert,
                                               eevee::world_irradiance::resolve);
