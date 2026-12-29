/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_realtime_sky_lib.bsl.hh"

namespace realtime_sky {

struct Transmittance {
  [[push_constant]] const float4 weather;
  [[image(0, write, SFLOAT_16_16_16_16)]] image2D lut_img;
};

[[compute, local_size(8, 8)]]
void transmittance_main([[resource_table]] Transmittance &srt,
                        [[global_invocation_id]] const uint3 global_id)
{
  int2 texel = int2(global_id.xy);
  int2 size = imageSize(srt.lut_img);
  if (any(greaterThanEqual(texel, size))) {
    return;
  }

  /* Inverse of sunlight(). Resolve grazing paths and the dense lower atmosphere. */
  float2 uv = square(float2(texel) / float2(size - 1));
  float h = atmosphere_height * uv.y;
  float mu = mix(horizon_cosine(h), 1.0f, uv.x);
  float radial_dot = (earth_radius + h) * mu;
  float ray_length = distance_to_top(h, radial_dot);
  float4 optical_depth = float4(0.0f);
  const int steps = 64;
  float t = 0.0f;
  for (int i = 0; i < steps; i++) {
    float next_t = ray_length * square(float(i + 1) / float(steps));
    float altitude = height_at(h, radial_dot, 0.5f * (t + next_t));
    optical_depth += medium_at(altitude, srt.weather).extinction * (next_t - t);
    t = next_t;
  }
  imageStore(srt.lut_img, texel, exp(-optical_depth));
}

struct Multiscatter {
  [[push_constant]] const float4 weather;
  [[sampler(0)]] sampler2D transmittance_tx;
  [[image(0, write, SFLOAT_16_16_16_16)]] image2D lut_img;
};

[[compute, local_size(8, 8)]]
void multiscatter_main([[resource_table]] Multiscatter &srt,
                       [[global_invocation_id]] const uint3 global_id)
{
  int2 texel = int2(global_id.xy);
  int2 size = imageSize(srt.lut_img);
  if (any(greaterThanEqual(texel, size))) {
    return;
  }

  float2 uv = float2(texel) / float2(size - 1);
  float h = atmosphere_height * square(uv.y);
  float x = 2.0f * uv.x - 1.0f;
  float sun_z = x * abs(x);
  float4 luminance = float4(0.0f);
  float4 fraction_sum = float4(0.0f);
  /* Equal solid angle quadrature on a spherical Fibonacci lattice. */
  const int directions = 24;
  for (int i = 0; i < directions; i++) {
    float view_z = 2.0f * (float(i) + 0.5f) / float(directions) - 1.0f;
    float azimuth = float(i) * 2.39996323f;
    float cos_theta = view_z * sun_z + sin_from_cos(view_z) * sin_from_cos(sun_z) * cos(azimuth);
    float4 fraction;
    luminance += integrate(srt.transmittance_tx,
                           srt.transmittance_tx,
                           srt.weather,
                           h,
                           view_z,
                           sun_z,
                           cos_theta,
                           16,
                           true,
                           fraction);
    fraction_sum += fraction;
  }
  /* Sum all orders L_avg / (1 - f_avg), guarding fully scattering atmospheres. */
  float4 denominator = max(float(directions) - fraction_sum, float4(0.001f * float(directions)));
  imageStore(srt.lut_img, texel, luminance / denominator);
}

struct SkyView {
  [[push_constant]] const float4 weather;
  [[push_constant]] const float4 observer;
  [[push_constant]] const float sun_z;
  [[sampler(0)]] sampler2D transmittance_tx;
  [[sampler(1)]] sampler2D multiscatter_tx;
  [[image(0, write, SFLOAT_16_16_16_16)]] image2D lut_img;
};

[[compute, local_size(8, 8)]]
void view_main([[resource_table]] SkyView &srt, [[global_invocation_id]] const uint3 global_id)
{
  int2 texel = int2(global_id.xy);
  int2 size = imageSize(srt.lut_img);
  if (any(greaterThanEqual(texel, size))) {
    return;
  }

  /* Only the angle relative to the sun matters. Both hemispheres meet at the true
   * horizon, with quadratic spacing to resolve the rapid change in optical depth. */
  float2 uv = float2(texel) / float2(size - 1);
  float horizon = asin(horizon_cosine(observer_height(srt.observer)));
  float v = 2.0f * uv.y - 1.0f;
  float elevation = mix(horizon, sign(v) * M_PI_2, square(v));
  float view_z = sin(elevation);
  float sun_z = clamp(srt.sun_z, -1.0f, 1.0f);
  float cos_theta = view_z * sun_z + cos(elevation) * sin_from_cos(sun_z) * cos(M_PI * uv.x);
  float4 radiance = sky_radiance(srt.transmittance_tx,
                                 srt.multiscatter_tx,
                                 srt.weather,
                                 srt.observer,
                                 view_z,
                                 sun_z,
                                 cos_theta);
  imageStore(srt.lut_img, texel, radiance);
}

}  // namespace realtime_sky

PipelineCompute eevee_realtime_sky_transmittance(realtime_sky::transmittance_main);
PipelineCompute eevee_realtime_sky_multiscatter(realtime_sky::multiscatter_main);
PipelineCompute eevee_realtime_sky_view(realtime_sky::view_main);
