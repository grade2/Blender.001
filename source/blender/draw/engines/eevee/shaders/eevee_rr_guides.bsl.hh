/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "eevee_bxdf.bsl.hh"
#include "eevee_defines.hh"
#include "eevee_gbuffer_read.bsl.hh"

namespace eevee::rr {

struct Guides {
  [[image(0, write, SFLOAT_16_16_16_16)]] image2D normal_roughness;
  [[image(1, write, SFLOAT_16_16_16_16)]] image2D diffuse_albedo;
  [[image(2, write, SFLOAT_16_16_16_16)]] image2D specular_albedo;
};

[[compute, local_size(FILM_GROUP_SIZE, FILM_GROUP_SIZE, 1)]]
void capture([[resource_table]] Guides &guides,
             [[resource_table]] const gbuffer::Reader &reader,
             [[global_invocation_id]] const uint3 global_id)
{
  const int2 texel = int2(global_id.xy);
  if (any(greaterThanEqual(texel, imageSize(guides.normal_roughness)))) {
    return;
  }
  float3 normal = float3(0.0f, 0.0f, 1.0f);
  float roughness = 1.0f;
  float3 diffuse = float3(0.0f);
  float3 specular = float3(0.0f);
  const gbuffer::Layers layers = reader.read_layers(texel);
  const int count = int(layers.header.closure_len());
  if (count > 0) {
    normal = layers.surface_N();
  }
  for (int i = 0; i < GBUFFER_LAYER_MAX; i++) [[unroll]] {
    if (i < count) {
      const BsdfClosure cl = layers.layer[i];
      if (cl.type == CLOSURE_BSDF_MICROFACET_GGX_REFLECTION_ID) {
        specular += cl.color;
        roughness = min(roughness, cl.perceived_roughness());
      }
      else if (cl.type == CLOSURE_BSDF_DIFFUSE_ID || cl.type == CLOSURE_BSDF_OREN_NAYAR_ID ||
               cl.type == CLOSURE_BSSRDF_BURLEY_ID)
      {
        diffuse += cl.color;
      }
    }
  }
  imageStore(guides.normal_roughness, texel, float4(normal, roughness));
  imageStore(guides.diffuse_albedo, texel, float4(clamp(diffuse, 0.0f, 1.0f), 1.0f));
  imageStore(guides.specular_albedo, texel, float4(clamp(specular, 0.0f, 1.0f), 1.0f));
}

}  // namespace eevee::rr

PipelineCompute eevee_rr_guides(eevee::rr::capture);
