/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/**
 * Hillaire, "A Scalable and Production Ready Sky and Atmosphere Rendering Technique".
 * T, M and the view LUT store four wavelengths (630, 560, 490, 430 nm) for unit sunlight.
 * Use the density profiles and spectra from intern/sky/source/sky_multiple_scattering.cpp.
 * Distances are in km; zenith cosines are relative to the local vertical.
 */

#include "gpu_shader_compat.hh"
#include "gpu_shader_math_base.bsl.hh"
#include "gpu_shader_math_constants.bsl.hh"

namespace realtime_sky {

static constexpr float earth_radius = 6371.0f;
static constexpr float atmosphere_height = 100.0f;

float observer_height(float4 observer)
{
  return clamp(observer.x * 0.001f, 0.0f, atmosphere_height);
}

/* Keep h separate from the radius when solving sphere intersections. In particular,
 * (R + h)^2 - R^2 loses most of its precision for observers close to sea level. */
float horizon_distance_squared(float h)
{
  return h * (2.0f * earth_radius + h);
}

float horizon_cosine(float h)
{
  return -sqrt(horizon_distance_squared(h)) / (earth_radius + h);
}

float distance_to_top(float h, float radial_dot)
{
  float delta = (atmosphere_height - h) * (2.0f * earth_radius + atmosphere_height + h);
  return sqrt(square(radial_dot) + delta) - radial_dot;
}

float height_at(float h, float radial_dot, float t)
{
  float d = max(0.0f, horizon_distance_squared(h) + t * (2.0f * radial_dot + t));
  return d / (sqrt(square(earth_radius) + d) + earth_radius);
}

struct Medium {
  float4 rayleigh;
  float4 mie;
  float4 extinction;
};

Medium medium_at(float h, float4 weather)
{
  float air = weather.x * exp(-0.07771971f * pow(h, 1.16364243f));
  float aerosol = weather.y * exp(-h / 0.73f);
  float log_h = log(max(h, 1e-4f));
  float ozone = weather.z * exp(-5.55555556f * square(log_h - 3.22261f) - log_h);

  /* Cross sections folded with the reference number densities and 334.5 Dobson units. */
  Medium medium;
  medium.rayleigh = air * float4(0.006605f, 0.01067f, 0.01842f, 0.03156f);
  medium.mie = aerosol * float4(0.021764f, 0.024230f, 0.028651f, 0.032880f);
  medium.extinction = medium.rayleigh + medium.mie +
                      aerosol * float4(0.000393f, 0.000632f, 0.001090f, 0.001858f) +
                      ozone * float4(0.043964f, 0.049561f, 0.017082f, 0.001397f);
  return medium;
}

/* LUT endpoints are sampled at texel centers, including the poles and both sides of the
 * relative azimuth range. The clamp sampler never interpolates across a wrap seam. */
float4 lookup(sampler2D lut, float2 uv)
{
  float2 size = float2(textureSize(lut, 0));
  return textureLod(lut, (uv * (size - 1.0f) + 0.5f) / size, 0.0f);
}

float4 sunlight(sampler2D transmittance, float h, float sun_z)
{
  float horizon = horizon_cosine(h);
  if (sun_z < horizon) {
    return float4(0.0f);
  }
  float2 uv = float2((sun_z - horizon) / (1.0f - horizon), h / atmosphere_height);
  return lookup(transmittance, sqrt(uv));
}

/**
 * Integrate radiance and, for M, the fraction of isotropic incident light scattered back
 * along the ray. The `isotropic` switch is constant at each call site: M only reads T,
 * while both the view LUT and arbitrary material directions read T and M.
 */
float4 integrate(sampler2D transmittance,
                 sampler2D multiscatter,
                 float4 weather,
                 float h,
                 float view_z,
                 float sun_z,
                 float cos_theta,
                 int steps,
                 bool isotropic,
                 float4 &fraction)
{
  float radial_dot = (earth_radius + h) * view_z;
  bool ground = view_z < horizon_cosine(h);
  float ray_length = distance_to_top(h, radial_dot);
  if (ground) {
    float d = horizon_distance_squared(h);
    ray_length = d / (sqrt(max(0.0f, square(radial_dot) - d)) - radial_dot);
  }

  /* Rayleigh and Henyey-Greenstein phase functions, g = 0.8. */
  float den = 1.64f - 1.6f * cos_theta;
  float rayleigh_phase = (3.0f / 16.0f) * M_1_PI * (1.0f + square(cos_theta));
  float mie_phase = (0.25f * M_1_PI * 0.36f) / (den * sqrt(den));
  float4 radiance = float4(0.0f);
  float4 throughput = float4(1.0f);
  fraction = float4(0.0f);
  float t = 0.0f;
  for (int i = 0; i < steps; i++) {
    /* Concentrate samples at the near end for the sky and the far end for the ground. */
    float u = float(i + 1) / float(steps);
    float next_t = ray_length * u * (ground ? 2.0f - u : u);
    float mid = 0.5f * (t + next_t);
    float altitude = height_at(h, radial_dot, mid);
    float mu = ((earth_radius + h) * sun_z + mid * cos_theta) / (earth_radius + altitude);
    Medium medium = medium_at(altitude, weather);
    float4 scattering = medium.rayleigh + medium.mie;
    float4 direct = sunlight(transmittance, altitude, mu);

    /* Exact integral for a homogeneous segment, with its vacuum limit for thin layers. */
    float dt = next_t - t;
    float4 tau = medium.extinction * dt;
    float4 attenuation = exp(-tau);
    float4 weight = throughput * dt *
                    select((1.0f - attenuation) / max(tau, float4(1e-4f)),
                           1.0f - 0.5f * tau,
                           lessThan(tau, float4(1e-4f)));
    if (isotropic) {
      fraction += weight * scattering;
      radiance += weight * scattering * direct * (0.25f * M_1_PI);
    }
    else {
      float2 uv = float2(0.5f + 0.5f * sign(mu) * sqrt(abs(mu)),
                         sqrt(altitude / atmosphere_height));
      float4 multiple = lookup(multiscatter, uv);
      float4 phase = medium.rayleigh * rayleigh_phase + medium.mie * mie_phase;
      radiance += weight * (direct * phase + multiple * scattering);
    }
    throughput *= attenuation;
    t = next_t;
  }
  /* The ground illuminates the atmosphere; like the existing sky, the view itself
   * includes only in-scattered radiance up to the first intersection. */
  if (isotropic && ground) {
    float mu = ((earth_radius + h) * sun_z + ray_length * cos_theta) / earth_radius;
    float reflected = weather.w * M_1_PI * max(mu, 0.0f);
    radiance += throughput * sunlight(transmittance, 0.0f, mu) * reflected;
  }
  return radiance;
}

float4 sky_radiance(sampler2D transmittance,
                    sampler2D multiscatter,
                    float4 weather,
                    float4 observer,
                    float view_z,
                    float sun_z,
                    float cos_theta)
{
  float4 unused;
  return integrate(transmittance,
                   multiscatter,
                   weather,
                   observer_height(observer),
                   view_z,
                   sun_z,
                   cos_theta,
                   observer.w > 0.5f ? 48 : 24,
                   false,
                   unused);
}

}  // namespace realtime_sky
