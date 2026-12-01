/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_material_interface.bsl.hh"

[[node]]
void node_vertex_input(
    ShadingData &sd, float3 &position, float3 &normal, float3 &tangent, float &handedness)
{
  position = sd.vertex_position;
  normal = sd.vertex_normal;
  tangent = sd.vertex_tangent.xyz;
  handedness = sd.vertex_tangent.w;
}

[[node]]
void node_vertex_attribute(
    float4 attribute_value, float4 &color, float3 &vector, float &factor, float &alpha)
{
  color = attribute_value;
  vector = attribute_value.xyz;
  factor = (attribute_value.x + attribute_value.y + attribute_value.z) / 3.0f;
  alpha = attribute_value.w;
}

[[node]]
void node_vertex_uv(float4 attribute_value, float3 &uv)
{
  uv = float3(attribute_value.xy, 0.0f);
}

[[node]]
void node_vertex_texture_lod(float3 uv, float lod, sampler2D image, float4 &color, float &alpha)
{
  color = textureLod(image, uv.xy, max(lod, 0.0f));
  alpha = color.a;
}

[[node]]
void node_vertex_output(float3 position,
                        float3 normal,
                        float3 tangent,
                        float handedness,
                        float4 connected,
                        float4 tangent_attr,
                        ShadingData &sd,
                        float4x4 &result)
{
  result = float4x4(float4(connected.x != 0.0f ? position : float3(sd.vertex_position), 1.0f),
                    float4(connected.y != 0.0f ? normal : float3(sd.vertex_normal), 0.0f),
                    float4(connected.z != 0.0f ? tangent : sd.vertex_tangent.xyz,
                           connected.w != 0.0f ? handedness : sd.vertex_tangent.w),
                    float4(0.0f));
}
