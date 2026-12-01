/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "GPU_shader_shared_utils.hh"
struct [[host_shared]] ComputeGridExpression {
  int4 operation; /* ValueOp,a,b,c */
  int4 source;    /* GridInput,offsetX,offsetY,reflectionMask */
  float4 value;
};
struct [[host_shared]] ComputeGridStatus {
  uint max_speed_bits;
  uint invalid_values;
  uint completed_steps;
  uint overflow;
  float simulated_time;
  float step_time;
  float _pad0;
  float _pad1;
};
