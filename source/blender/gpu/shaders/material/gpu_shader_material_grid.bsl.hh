/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "gpu_shader_material_interface.bsl.hh"

[[node]] void node_vertex_grid_sample(float3 uv,
                                      KernelGlobals &kg,
                                      ShadingData & /*sd*/,
                                      float4 &value,
                                      float3 &gradient,
                                      float &valid)
{
  kg.grid_sample(uv, value, gradient, valid);
}
