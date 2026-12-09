/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"

[[node]]
void node_vertex_interpolate_float(float value, float &out_value)
{
  out_value = value;
}

[[node]]
void node_vertex_interpolate_vector(float3 value, float3 &out_value)
{
  out_value = value;
}
