/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_material_interface.bsl.hh"

[[node]] void node_screen_buffer_write(float4 data, float4 &result)
{
  result = data;
}

[[node]]
void node_screen_buffer_read(float3 uv,
                             float3 offset,
                             float use_uv,
                             float linear_filter,
                             float valid,
                             sampler2D buffer_tx,
                             const ShadingData &sd,
                             float4 &color,
                             float &value,
                             float3 &vector,
                             float &valid_out,
                             float3 &pixel_size,
                             float3 &resolution)
{
  /* Non-camera, vertex and unsupported surface variants have no screen domain. */
  valid_out = (sd.screen_uv.x < 0.0f) ? 0.0f : valid;
  if (valid_out < 0.0f) {
    /* Negative constants identify history slots, not current-frame dependencies. */
    int slot = int(-valid_out) - 1;
    valid_out = 0.0f;
    if (slot < 128) {
      uint bits = uint(sd.screen_history_valid[slot / 32]);
      valid_out = float((bits >> uint(slot % 32)) & 1u);
    }
  }
  color = float4(0.0f);
  pixel_size = float3(0.0f);
  resolution = float3(0.0f);
  if (valid_out > 0.0f) {
    int2 size = textureSize(buffer_tx, 0);
    resolution = float3(float2(size), 0.0f);
    pixel_size = float3(1.0f / float2(size), 0.0f);
    float2 coord = (use_uv > 0.0f) ? uv.xy : float2(sd.screen_uv);
    coord = saturate(coord + offset.xy * pixel_size.xy);
    if (linear_filter > 0.0f) {
      color = textureLod(buffer_tx, coord, 0.0f);
    }
    else {
      int2 texel = min(int2(coord * float2(size)), size - int2(1));
      color = texelFetch(buffer_tx, texel, 0);
    }
  }
  value = color.x;
  vector = color.xyz;
}
