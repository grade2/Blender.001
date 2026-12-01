/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"
#include "NOD_compute_grid.hh"
#include <string>

namespace blender::gpu {
class Shader;
class StorageBuf;
}  // namespace blender::gpu
namespace blender::draw::compute {
using GridInput = nodes::compute::GridInput;
using GridExpression = nodes::compute::GridExpression;
using GridPhase = nodes::compute::GridPhase;
using GridConfig = nodes::compute::GridConfig;
using GridProgram = nodes::compute::GridProgram;
/** Generic expression plan builder; the shader has no shallow-water special opcode.
 * State=(water depth, X momentum, Y momentum, unused).
 * Uses conservative local Lax-Friedrichs/Rusanov flux and reflecting walls. */
GridProgram shallow_water_program(const GridConfig &config,
                                  float gravity = 9.81f,
                                  float minimum_height = 1e-5f);

class GridRuntime {
  gpu::StorageBuf *states_[2] = {nullptr, nullptr};
  gpu::StorageBuf *expressions_ = nullptr;
  gpu::StorageBuf *status_ = nullptr;
  gpu::Shader *shader_ = nullptr;
  GridProgram program_;
  int current_ = 0;
  std::string error_;

 public:
  GridRuntime() = default;
  ~GridRuntime();
  GridRuntime(const GridRuntime &) = delete;
  GridRuntime &operator=(const GridRuntime &) = delete;
  bool initialize(const GridProgram &, Span<float4> initial);
  bool reset(Span<float4> initial);
  /** Exactly max_step-sized requests; CFL may reduce the simulated GPU step.
   * Returns false rather than silently discarding time beyond max_substeps. */
  bool advance(float seconds);
  gpu::StorageBuf *state() const
  {
    return states_[current_];
  }
  gpu::StorageBuf *status() const
  {
    return status_;
  }
  uint32_t width() const
  {
    return program_.config.width;
  }
  uint32_t height() const
  {
    return program_.config.height;
  }
  const std::string &error() const
  {
    return error_;
  }
};
}  // namespace blender::draw::compute
