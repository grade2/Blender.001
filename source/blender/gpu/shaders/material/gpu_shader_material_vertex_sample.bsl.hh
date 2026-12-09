/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"

[[node]]
void node_vertex_zone_input_float(float value, float &result)
{
  result = value;
}

[[node]]
void node_vertex_zone_output_float(float value, float &result)
{
#ifdef GPU_VERTEX_SHADER
  result = value;
#else
  result = 0.0f;
#endif
}

[[node]]
void node_vertex_zone_input_vector(float3 value, float3 &result)
{
  result = value;
}

[[node]]
void node_vertex_zone_output_vector(float3 value, float3 &result)
{
#ifdef GPU_VERTEX_SHADER
  result = value;
#else
  result = float3(0.0f);
#endif
}

[[node]]
void node_vertex_zone_input_color(float4 value, float4 &result)
{
  result = value;
}

[[node]]
void node_vertex_zone_output_color(float4 value, float4 &result)
{
#ifdef GPU_VERTEX_SHADER
  result = value;
#else
  result = float4(0.0f);
#endif
}

[[node]]
void node_vertex_sample_float(float value, float &out_value)
{
#ifdef GPU_VERTEX_SHADER
  out_value = value;
#else
  out_value = 0.0f;
#endif
}

[[node]]
void node_vertex_sample_vector(float3 value, float3 &out_value)
{
#ifdef GPU_VERTEX_SHADER
  out_value = value;
#else
  out_value = float3(0.0f);
#endif
}

[[node]]
void node_vertex_sample_shading_normal(float4 normal, float3 &out_normal)
{
  out_normal = normal.xyz;
}

[[node]]
void node_vertex_sample_geometric_normal(float4 normal, float3 &out_normal)
{
  out_normal = normal.xyz;
}
