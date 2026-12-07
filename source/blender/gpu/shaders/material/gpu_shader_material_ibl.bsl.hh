/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_material_interface.bsl.hh"

[[node]]
void node_ibl_diffuse(float3 normal, KernelGlobals &kg, const ShadingData &sd, float4 &color)
{
  color = float4(ibl_diffuse(kg, sd, normal), 1.0f);
}

[[node]]
void node_ibl_world_diffuse(float3 normal, KernelGlobals &kg, const ShadingData &sd, float4 &color)
{
  color = float4(ibl_world_diffuse(kg, sd, normal), 1.0f);
}

[[node]]
void node_ibl_reflection(
    float3 normal, float roughness, KernelGlobals &kg, const ShadingData &sd, float4 &color)
{
  color = float4(ibl_reflection(kg, sd, normal, roughness), 1.0f);
}
