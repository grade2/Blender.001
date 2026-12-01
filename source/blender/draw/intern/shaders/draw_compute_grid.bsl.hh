/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "draw_compute_grid_shared.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"
namespace draw {
struct ComputeGrid {
  [[storage(0, read)]] const float4 (&grid_input)[];
  [[storage(1, write)]] float4 (&grid_output)[];
  [[storage(2, read)]] const ComputeGridExpression (&grid_expressions)[];
  [[storage(3, read_write)]] ComputeGridStatus &grid_status;
  [[push_constant]] int width;
  [[push_constant]] int height;
  [[push_constant]] int expression_count;
  [[push_constant]] int output_expression;
  [[push_constant]] int speed_expression;
  [[push_constant]] int mode; /* 0 reduce, 1 update, 2 finish */
  [[push_constant]] float requested_step;
  [[push_constant]] float cell_size;
  [[push_constant]] float cfl;

  float4 read_state(int2 xy, ComputeGridExpression expr) const
  {
    int2 p = xy + expr.source.yz;
    bool reflect_x = p.x < 0 || p.x >= width;
    bool reflect_y = p.y < 0 || p.y >= height;
    p = clamp(p, int2(0), int2(width - 1, height - 1));
    float4 value = grid_input[p.y * width + p.x];
    if (reflect_x && (expr.source.w & 1) != 0) {
      value.y = -value.y;
    }
    if (reflect_y && (expr.source.w & 2) != 0) {
      value.z = -value.z;
    }
    return value;
  }
  float step_size() const
  {
    float speed = uintBitsToFloat(grid_status.max_speed_bits);
    return speed > 0.0f ? min(requested_step, cfl * cell_size / speed) : requested_step;
  }
  float4 evaluate(int2 xy, int target) const
  {
    float4 values[256];
    for (int n = 0; n < expression_count; n++) {
      ComputeGridExpression expr = grid_expressions[n];
      int opcode = expr.operation.x;
      int ai = expr.operation.y, bi = expr.operation.z, ci = expr.operation.w;
      float4 a = ai >= 0 && ai < n ? values[ai] : float4(0.0f);
      float4 b = bi >= 0 && bi < n ? values[bi] : float4(0.0f);
      float4 c = ci >= 0 && ci < n ? values[ci] : float4(0.0f);
      float4 result = expr.value;
      if (expr.source.x == 1) {
        result = read_state(xy, expr);
      }
      else if (expr.source.x == 2) {
        result = float4(float2(xy), float(width), float(height));
      }
      else if (expr.source.x == 3) {
        result = float4(step_size());
      }
      else if (expr.source.x == 4) {
        result = float4(grid_status.simulated_time);
      }
      else if (expr.source.x == 5) {
        result = sqrt(max(a, float4(0.0f)));
      }
      else {
        switch (opcode) {
          case 0:
            break;
          case 6:
            result = a + b;
            break;
          case 7:
            result = a - b;
            break;
          case 8:
            result = a * b;
            break;
          case 9:
            result = float4(b.x != 0.0f ? a.x / b.x : 0.0f,
                            b.y != 0.0f ? a.y / b.y : 0.0f,
                            b.z != 0.0f ? a.z / b.z : 0.0f,
                            b.w != 0.0f ? a.w / b.w : 0.0f);
            break;
          case 10:
            result = min(a, b);
            break;
          case 11:
            result = max(a, b);
            break;
          case 12:
            result = float4(a.x < b.x ? 1.0f : 0.0f);
            break;
          case 13:
            result = float4(a.x > b.x ? 1.0f : 0.0f);
            break;
          case 14:
            result = float4(a.x == b.x ? 1.0f : 0.0f);
            break;
          case 15:
            result = a.x != 0.0f ? b : c;
            break;
          case 16:
            result = float4(a.x, b.x, c.x, expr.value.w);
            break;
          case 17:
            result = float4(a.x);
            break;
          case 18:
            result = float4(a.y);
            break;
          case 19:
            result = float4(a.z);
            break;
          case 20:
            result = float4(length(a.xyz));
            break;
          case 21:
            result = float4(safe_normalize(a.xyz), 0.0f);
            break;
          case 22:
            result = sin(a);
            break;
          case 23:
            result = cos(a);
            break;
          case 24:
            result = floor(a);
            break;
          case 25:
            result = abs(a);
            break;
        }
      }
      values[n] = result;
      if (n == target) {
        return result;
      }
    }
    return float4(0.0f);
  }
};
[[compute, local_size(8, 8)]] void compute_grid_main(
    [[resource_table]] ComputeGrid &srt, [[global_invocation_id]] const uint3 global_id)
{
  if (srt.mode == 3) {
    if (all(equal(global_id, uint3(0u)))) {
      srt.grid_status.max_speed_bits = 0u;
    }
    return;
  }
  if (srt.mode == 2) {
    if (all(equal(global_id, uint3(0u)))) {
      float dt = srt.step_size();
      srt.grid_status.step_time = dt;
      srt.grid_status.simulated_time += dt;
      srt.grid_status.completed_steps++;
    }
    return;
  }
  if (global_id.x >= uint(srt.width) || global_id.y >= uint(srt.height)) {
    return;
  }
  int2 xy = int2(global_id.xy);
  if (srt.mode == 0) {
    float speed = srt.evaluate(xy, srt.speed_expression).x;
    if (isnan(speed) || isinf(speed) || speed < 0.0f) {
      atomicAdd(srt.grid_status.invalid_values, 1u);
    }
    else {
      atomicMax(srt.grid_status.max_speed_bits, floatBitsToUint(speed));
    }
    return;
  }
  float4 value = srt.evaluate(xy, srt.output_expression);
  if (any(isnan(value)) || any(isinf(value))) {
    atomicAdd(srt.grid_status.invalid_values, 1u);
    value = srt.grid_input[xy.y * srt.width + xy.x];
  }
  srt.grid_output[xy.y * srt.width + xy.x] = value;
}
PipelineCompute compute_grid(compute_grid_main);
}  // namespace draw
