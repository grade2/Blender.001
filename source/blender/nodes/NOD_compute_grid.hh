/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "NOD_compute_types.hh"

namespace blender::nodes::compute {
enum class GridInput : uint32_t { Arithmetic, State, Coordinates, DeltaTime, Time, SquareRoot };
struct GridExpression {
  Expression expression;
  GridInput input = GridInput::Arithmetic;
  int2 offset = int2(0);
  uint32_t reflection_mask = 0;
};
struct GridPhase {
  Vector<GridExpression> expressions;
  int output = -1;
  int speed = -1;
};
struct GridConfig {
  uint32_t width = 64, height = 64;
  float cell_size = 0.1f;
  float max_step = 0.005f;
  float cfl = 0.4f;
  uint32_t max_substeps = 64;
};
struct GridProgram {
  GridConfig config;
  Vector<GridPhase> phases;
};
struct CompileGridResult {
  GridProgram program;
  Vector<float4> initial;
  bool paused = false;
  bool reset = false;
  int start_frame = 1;
  float delta = 0.005f;
  Vector<CompileError> errors;
  bool valid() const
  {
    return errors.is_empty();
  }
};
CompileGridResult compile_grid(const bNodeTree &tree);
}  // namespace blender::nodes::compute
namespace blender {
void register_compute_grid_nodes();
}
