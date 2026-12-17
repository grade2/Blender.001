/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "gpu_shader_material_interface.bsl.hh"

[[node]]
void node_material_buffer_read(float initial, int slot, int mode, int index, int read_id,
                               KernelGlobals &kg, ShadingData &sd, float &value, float &valid)
{
  float4 record = material_buffer_read_impl(kg, sd, slot, mode, index, read_id, 0);
  value = record.x + (1.0f - record.w) * initial;
  valid = record.w;
}
[[node]]
void node_material_buffer_read_vector(float3 initial, int slot, int mode, int index, int read_id,
                                      KernelGlobals &kg, ShadingData &sd, float3 &value, float &valid)
{
  float4 record = material_buffer_read_impl(kg, sd, slot, mode, index, read_id, 1);
  value = record.xyz + (1.0f - record.w) * initial;
  valid = record.w;
}
[[node]]
void node_material_buffer_write(float value, int slot, KernelGlobals &kg, ShadingData &sd,
                                float &out_value)
{
  material_buffer_write_impl(kg, sd, slot, float3(value, 0.0f, 0.0f), 0);
  out_value = value;
}
[[node]]
void node_material_buffer_write_vector(float3 value, int slot, KernelGlobals &kg, ShadingData &sd,
                                       float3 &out_value)
{
  material_buffer_write_impl(kg, sd, slot, value, 1);
  out_value = value;
}
[[node]]
void node_material_buffer_statistics(int slot, KernelGlobals &kg, ShadingData &sd,
                                     float &minimum, float &maximum, float &mean,
                                     int &count, float &valid)
{
  float4 record = material_buffer_statistics_impl(kg, slot);
  minimum = record.x;
  maximum = record.y;
  mean = record.z;
  count = int(floatBitsToUint(record.w));
  valid = count > 0 ? 1.0f : 0.0f;
}
[[node]]
void node_material_buffer_neighborhood(int slot, int read_id, KernelGlobals &kg, ShadingData &sd,
                                       float &minimum, float &maximum, float &mean,
                                       int &count, float &valid, float &difference)
{
  float4 record = material_buffer_neighborhood_impl(kg, sd, slot, read_id, count);
  minimum = record.x;
  maximum = record.y;
  mean = record.z;
  difference = record.w;
  valid = count > 0 ? 1.0f : 0.0f;
}
[[node]]
void node_material_buffer_vertex_info(KernelGlobals &kg, ShadingData &sd, int &index, int &count)
{
  material_buffer_vertex_info_impl(kg, sd, index, count);
}
[[node]]
void node_material_buffer_neighbor(int index, int ordinal, KernelGlobals &kg, ShadingData &sd,
                                   int &neighbor, int &count, float &valid)
{
  material_buffer_neighbor_impl(kg, sd, index, ordinal, neighbor, count, valid);
}
