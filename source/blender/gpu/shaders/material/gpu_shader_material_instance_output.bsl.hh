/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_material_interface.bsl.hh"

[[node]]
void node_instance_output_index(float &index)
{
  index = 0.0f;
}

[[node]]
void node_instance_output_displacement(float3 position, ShadingData &sd, float3 &displacement)
{
  displacement = position - float3(sd.P);
}
