/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_math_vector_reduce.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"
#include "gpu_shader_realtime_sky_lib.bsl.hh"

namespace realtime_sky {

float3 direction_or_zero(float3 v)
{
  /* Scale first so even very long vectors can be normalized without overflow. */
  float scale = reduce_max(abs(v));
  if (scale == 0.0f || any(compatible_isnan(v)) || any(compatible_isinf(v))) {
    return float3(0.0f);
  }
  return normalize(v / scale);
}

float4 sample_view(sampler2D sky_view, float h, float3 view, float3 sun)
{
  /* Mirrored relative azimuth in [0, pi]. At either pole the azimuth is immaterial. */
  float view_radius = max(length(view.xy), 1e-12f);
  float horizontal = view_radius * length(sun.xy);
  float cos_phi = dot(view.xy, sun.xy) / max(horizontal, 1e-12f);
  float u = acos(clamp(cos_phi, -1.0f, 1.0f)) * M_1_PI;
  float horizon = asin(horizon_cosine(h));
  float elevation = atan(view.z, view_radius);
  float delta = elevation - horizon;
  float span = M_PI_2 - sign(delta) * horizon;
  float v = 0.5f + 0.5f * sign(delta) * sqrt(abs(delta) / span);
  /* Do not interpolate across the discontinuity between ground and atmosphere rays. */
  float half_texel = 0.5f / float(textureSize(sky_view, 0).y - 1);
  v = view.z < horizon_cosine(h) ? min(v, 0.5f - half_texel) : max(v, 0.5f + half_texel);
  return lookup(sky_view, float2(u, v));
}

float4 sample_disc(sampler2D transmittance, float h, float3 view, float3 sun, float2 disc)
{
  /* Work in squared chord lengths: unlike 1 - cos(radius), these stay accurate
   * even for very small discs. The solid angle of the cap is pi times chord^2. */
  float chord_squared = 4.0f * square(sin(0.25f * max(disc.x, 0.0005f)));
  float offset_squared = dot(view - sun, view - sun);
  if (offset_squared >= chord_squared) {
    return float4(0.0f);
  }
  float limb = 0.4f + 0.6f * sqrt(max(0.0f, 1.0f - offset_squared / chord_squared));
  return sunlight(transmittance, h, view.z) * (disc.y * limb * M_1_PI / chord_squared);
}

float3 spectrum_to_xyz(float4 spectrum)
{
  /* Solar spectral irradiance and quadrature from sky_multiple_scattering.cpp. */
  float4 light = spectrum * float4(1.679f, 1.828f, 1.986f, 1.307f);
  return float3(dot(light, float4(53.386918f, 43.904844f, 1.613728f, 20.762669f)),
                dot(light, float4(22.981338f, 71.347796f, 18.422961f, 2.361421f)),
                dot(light, float4(0.0f, 0.102507f, 31.742921f, 110.480096f)));
}

}  // namespace realtime_sky

[[node]]
void node_tex_realtime_sky(float3 co,
                           float3 sun_direction,
                           float4 weather,
                           float4 observer,
                           float2 disc,
                           float use_view,
                           float3 xyz_to_r,
                           float3 xyz_to_g,
                           float3 xyz_to_b,
                           sampler2D transmittance,
                           sampler2D multiscatter,
                           sampler2D sky_view,
                           float4 &color)
{
  float3 sun = realtime_sky::direction_or_zero(sun_direction);
  if (dot(sun, sun) == 0.0f) {
    sun = float3(
        cos(observer.y) * sin(observer.z), cos(observer.y) * cos(observer.z), sin(observer.y));
  }
  float3 view = realtime_sky::direction_or_zero(co);
  if (dot(view, view) == 0.0f) {
    view = float3(0.0f, 0.0f, 1.0f);
  }

  float h = realtime_sky::observer_height(observer);
  float4 spectrum;
  if (use_view > 0.5f) {
    spectrum = realtime_sky::sample_view(sky_view, h, view, sun);
  }
  else {
    spectrum = realtime_sky::sky_radiance(
        transmittance, multiscatter, weather, observer, view.z, sun.z, dot(view, sun));
  }
  if (disc.x > 0.0f && disc.y > 0.0f) {
    spectrum += realtime_sky::sample_disc(transmittance, h, view, sun, disc);
  }
  float3 xyz = realtime_sky::spectrum_to_xyz(spectrum);
  color = float4(dot(xyz_to_r, xyz), dot(xyz_to_g, xyz), dot(xyz_to_b, xyz), 1.0f);
}
