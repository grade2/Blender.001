/* SPDX-FileCopyrightText: 2017-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw_engine
 *
 * Surface-stable stochastic transparency implementation. Multiple underlying sampling hashes can
 * be used.
 *
 * References:
 *
 *  [wymn2017]  Chris Wyman and Morgan McGuire
 *              Hashed Alpha Testing
 *              ACM I3D 2017
 *              https://research.nvidia.com/labs/rtr/publication/wyman2017hashed/
 */

#pragma once

#include "eevee_utility_tx.bsl.hh"
#include "gpu_shader_compat.hh"
#include "gpu_shader_sampling.bsl.hh"

namespace eevee::hashed_transparency {

/**
 * Surface-stable alpha testing [wymn2017], using PCG as the underlying hash.
 */
float alpha_threshold(float hash_scale, float hash_offset, float3 P)
{
  /* Find the discretized derivatives of our coordinates. */
  float max_deriv = max(length(gpu_dfdx(P)), length(gpu_dfdy(P)));
  float pix_scale = 1.0f / (hash_scale * max_deriv);
  /* Find two nearest log-discretized noise scales. */
  float pix_scale_log = log2(pix_scale);
  float2 pix_scales;
  pix_scales.x = exp2(floor(pix_scale_log));
  pix_scales.y = exp2(ceil(pix_scale_log));
  /* Compute alpha thresholds at our two noise scales. */
  float2 alpha;
  alpha.x = random::pcg(floor(pix_scales.x * P));
  alpha.y = random::pcg(floor(pix_scales.y * P));
  /* Factor to interpolate lerp with. */
  float fac = fract(log2(pix_scale));
  /* Interpolate alpha threshold from noise at two scales. */
  float x = mix(alpha.x, alpha.y, fac);
  /* Pass into CDF to compute uniformly distributed threshold. */
  float a = min(fac, 1.0f - fac);
  float one_a = 1.0f - a;
  float denom = 1.0f / (2 * a * one_a);
  float one_x = (1 - x);
  float3 cases = float3((x * x) * denom, (x - 0.5f * a) / one_a, 1.0f - (one_x * one_x * denom));
  /* Find our final, uniformly distributed alpha threshold. */
  float threshold = (x < one_a) ? ((x < a) ? cases.x : cases.y) : cases.z;
  /* Jitter the threshold for TAA accumulation. */
  threshold = fract(threshold + hash_offset);
  /* Avoids threshold == 0. */
  threshold = clamp(threshold, 1.0e-6f, 1.0f);
  return threshold;
}

/** Offset the complete mask per geometric plane, rather than randomizing each fragment. */
float blue_noise_threshold(const UtilityTexture &util_tx,
                           int2 pixel,
                           float3 position,
                           float3 normal,
                           uint resource_id,
                           int mode,
                           uint phase)
{
  /* Canonicalize the plane orientation so view handedness does not change its key. */
  float3 axis = abs(normal);
  float sign_component = (axis.x >= max(axis.y, axis.z)) ? normal.x :
                         (axis.y >= axis.z)            ? normal.y :
                                                         normal.z;
  normal = (sign_component < 0.0f) ? -normal : normal;
  float3 normal_key = round(normal * 64.0f) + 0.0f;
  float distance_key = round(dot(normal, position) * 4096.0f) + 0.0f;
  uint seed = random::detail::pcg(resource_id ^ floatBitsToUint(distance_key));
  seed = random::detail::pcg(seed ^ floatBitsToUint(normal_key.x));
  seed = random::detail::pcg(seed ^ floatBitsToUint(normal_key.y));
  seed = random::detail::pcg(seed ^ floatBitsToUint(normal_key.z));
  pixel += int2(int(seed & 127u), int((seed >> 7u) & 127u));

  if (mode == TRANSPARENCY_NOISE_BLUE_NOISE) {
    return clamp(util_tx.fetch(float2(pixel), UTIL_BLUE_NOISE_LAYER).r, 1.0e-6f, 1.0f);
  }

  /* The four channels of each utility layer hold four consecutive temporal slices. */
  uint phase_offset = seed >> 14u;
  int slice = int((phase + phase_offset) % UTIL_TRANSPARENCY_STBN_DEPTH);
  int layer = UTIL_TRANSPARENCY_STBN_LAYER + slice / 4;
  return util_tx.fetch(float2(pixel), float(layer))[slice % 4];
}

}  // namespace eevee::hashed_transparency
