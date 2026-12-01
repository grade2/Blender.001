/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "GPU_shader_shared_utils.hh"
#ifndef GPU_SHADER
namespace blender {
#endif

struct [[host_shared]] ComputeInstance {
  float4x4 transform;
  uint4 identity; /* stable ID, parent ID, root resource ID, copy index. */
  uint4 geometry; /* geometry handle, selected LOD, flags, reserved. */
  float4 bounds_min;
  float4 bounds_max;
  float4 custom;
  float4 attributes[8];
  uint4 attribute_mask; /* x contains validity bits for the eight static named fields. */
};
struct [[host_shared]] ComputeStreamHeader {
  uint offset;
  uint count;
  uint capacity;
  uint overflow;
};
struct [[host_shared]] ComputeInstruction {
  uint4 operation;  /* opcode, input A, input B, destination. */
  int4 expressions; /* value, translation, rotation, scale. */
  int4 options;     /* index expression, geometry start, geometry count, matrix. */
  int4 attribute_info;   /* slot, data type, reserved, reserved. */
};
struct [[host_shared]] ComputeExpression {
  int4 operation; /* opcode, a, b, c. */
  float4 value;
};
struct [[host_shared]] ComputeIndirectCommand {
  uint index_count;
  uint instance_count;
  uint first_index;
  uint base_vertex;
  uint first_instance;
  uint pad0;
  uint pad1;
  uint pad2;
};
struct [[host_shared]] ComputeGeometryDraw {
  uint index_count;
  uint first_index;
  uint base_vertex;
  uint geometry_id;
};
#ifndef GPU_SHADER
static_assert(sizeof(ComputeInstance) == 288);
static_assert(sizeof(ComputeStreamHeader) == 16);
static_assert(sizeof(ComputeIndirectCommand) == 32);
}  // namespace blender
#endif
