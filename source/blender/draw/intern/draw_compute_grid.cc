/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "draw_compute_grid.hh"
#include "GPU_capabilities.hh"
#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "draw_compute_grid_shared.hh"
#include <algorithm>
#include <cmath>

namespace blender::draw::compute {
namespace {
void release_grid(gpu::StorageBuf *&buffer)
{
  if (buffer) {
    GPU_storagebuf_free(buffer);
    buffer = nullptr;
  }
}
void bind_grid(gpu::Shader *shader, const char *name, gpu::StorageBuf *buffer)
{
  GPU_storagebuf_bind(buffer, GPU_shader_get_ssbo_binding(shader, name));
}
bool supported_grid_value(nodes::compute::ValueOp op)
{
  using nodes::compute::ValueOp;
  return op == ValueOp::Constant ||
         (uint32_t(op) >= uint32_t(ValueOp::Add) && uint32_t(op) <= uint32_t(ValueOp::Absolute));
}
}  // namespace
GridRuntime::~GridRuntime()
{
  release_grid(states_[0]);
  release_grid(states_[1]);
  release_grid(expressions_);
  release_grid(status_);
  if (shader_) {
    GPU_shader_free(shader_);
  }
}
bool GridRuntime::initialize(const GridProgram &program, Span<float4> initial)
{
  error_.clear();
  const GridConfig &cfg = program.config;
  const uint64_t cells = uint64_t(cfg.width) * cfg.height;
  if (cfg.width < 2 || cfg.height < 2 || cells > 1048576 || initial.size() != cells ||
      !(cfg.cell_size > 0.0f) || !std::isfinite(cfg.cell_size) || !(cfg.max_step > 0.0f) ||
      !std::isfinite(cfg.max_step) || !(cfg.cfl > 0.0f && cfg.cfl <= 0.5f) ||
      cfg.max_substeps == 0 || cfg.max_substeps > 4096 || program.phases.is_empty() ||
      program.phases.size() > 8)
  {
    error_ =
        "Grid requires 2D dimensions, <=1048576 cells, positive finite spacing/step, CFL<=0.5 and "
        "1..8 phases";
    return false;
  }
  if (cells * sizeof(float4) > GPU_max_storage_buffer_size()) {
    error_ = "Grid state exceeds GPU storage block capacity";
    return false;
  }
  for (const GridPhase &phase : program.phases) {
    if (phase.expressions.is_empty() || phase.expressions.size() > 256 || phase.output < 0 ||
        phase.output >= phase.expressions.size() || phase.speed < -1 ||
        phase.speed >= phase.expressions.size())
    {
      error_ = "Grid phases require <=256 ordered expressions and a valid output/speed";
      return false;
    }
    for (int i : phase.expressions.index_range()) {
      const GridExpression &e = phase.expressions[i];
      if (uint32_t(e.input) > uint32_t(GridInput::SquareRoot) ||
          (e.input == GridInput::Arithmetic && !supported_grid_value(e.expression.op)))
      {
        error_ = "Unsupported grid expression operation";
        return false;
      }
      if (ELEM(e.input, GridInput::Arithmetic, GridInput::SquareRoot)) {
        for (int operand : {e.expression.a, e.expression.b, e.expression.c}) {
          if (operand < -1 || operand >= i) {
            error_ = "Grid expressions must be a finite ordered DAG";
            return false;
          }
        }
      }
      if (abs(e.offset.x) > 1024 || abs(e.offset.y) > 1024 || e.reflection_mask > 3) {
        error_ = "Grid stencil offset/reflection is outside the explicit budget";
        return false;
      }
    }
  }
  if (!shader_) {
    shader_ = GPU_shader_create_from_info_name("draw_compute_grid");
  }
  if (!shader_) {
    error_ = "Grid compute shader failed compilation";
    return false;
  }
  release_grid(states_[0]);
  release_grid(states_[1]);
  release_grid(status_);
  release_grid(expressions_);
  program_ = program;
  states_[0] = GPU_storagebuf_create_ex(
      cells * sizeof(float4), initial.data(), GPU_USAGE_DYNAMIC, "GridStateA");
  states_[1] = GPU_storagebuf_create_ex(
      cells * sizeof(float4), initial.data(), GPU_USAGE_DYNAMIC, "GridStateB");
  status_ = GPU_storagebuf_create_ex(
      sizeof(ComputeGridStatus), nullptr, GPU_USAGE_DYNAMIC, "GridStatus");
  expressions_ = GPU_storagebuf_create_ex(
      256 * sizeof(ComputeGridExpression), nullptr, GPU_USAGE_DYNAMIC, "GridExpressions");
  if (!states_[0] || !states_[1] || !status_ || !expressions_) {
    error_ = "Grid allocation failed";
    return false;
  }
  current_ = 0;
  GPU_storagebuf_clear_to_zero(status_);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  return true;
}
bool GridRuntime::reset(Span<float4> initial)
{
  if (!states_[0] || initial.size() != uint64_t(width()) * height()) {
    error_ = "Grid reset state size does not match the allocated dimensions";
    return false;
  }
  GPU_storagebuf_update(states_[0], initial.data());
  GPU_storagebuf_update(states_[1], initial.data());
  GPU_storagebuf_clear_to_zero(status_);
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  current_ = 0;
  error_.clear();
  return true;
}
bool GridRuntime::advance(float seconds)
{
  if (!states_[0] || !shader_ || seconds < 0.0f || !std::isfinite(seconds)) {
    error_ = "Grid advance requires initialized state and finite nonnegative time";
    return false;
  }
  if (seconds == 0.0f) {
    return true;
  }
  const GridConfig &cfg = program_.config;
  const double steps_d = std::ceil(double(seconds) / cfg.max_step);
  if (steps_d > cfg.max_substeps) {
    error_ = "Grid advance exceeds the configured substep budget; no state changed";
    return false;
  }
  const int steps = int(steps_d);
  const float requested = seconds / steps;
  Vector<ComputeGridExpression> table(256);
  GPU_shader_bind(shader_);
  GPU_shader_uniform_1i(shader_, "width", cfg.width);
  GPU_shader_uniform_1i(shader_, "height", cfg.height);
  GPU_shader_uniform_1f(shader_, "requested_step", requested);
  GPU_shader_uniform_1f(shader_, "cell_size", cfg.cell_size);
  GPU_shader_uniform_1f(shader_, "cfl", cfg.cfl);
  bind_grid(shader_, "grid_expressions", expressions_);
  bind_grid(shader_, "grid_status", status_);
  auto bind_state = [&]() {
    bind_grid(shader_, "grid_input", states_[current_]);
    bind_grid(shader_, "grid_output", states_[1 - current_]);
  };
  auto dispatch = [&](int mode) {
    GPU_shader_uniform_1i(shader_, "mode", mode);
    GPU_compute_dispatch(
        shader_, mode >= 2 ? 1 : (cfg.width + 7) / 8, mode >= 2 ? 1 : (cfg.height + 7) / 8, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  };
  for (int step = 0; step < steps; step++) {
    bind_state();
    dispatch(3);
    for (const GridPhase &phase : program_.phases) {
      for (int i : phase.expressions.index_range()) {
        const GridExpression &e = phase.expressions[i];
        table[i] = {int4(int(e.expression.op), e.expression.a, e.expression.b, e.expression.c),
                    int4(int(e.input), e.offset.x, e.offset.y, int(e.reflection_mask)),
                    e.expression.value};
      }
      GPU_storagebuf_update(expressions_, table.data());
      GPU_shader_uniform_1i(shader_, "expression_count", phase.expressions.size());
      GPU_shader_uniform_1i(shader_, "output_expression", phase.output);
      GPU_shader_uniform_1i(shader_, "speed_expression", phase.speed);
      bind_state();
      if (phase.speed >= 0) {
        dispatch(0);
      }
      dispatch(1);
      current_ = 1 - current_;
    }
    bind_state();
    dispatch(2);
  }
  GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE | GPU_BARRIER_VERTEX_ATTRIB_ARRAY);
  GPU_shader_unbind();
  error_.clear();
  return true;
}

namespace {
struct GridBuilder {
  GridPhase phase;
  using V = nodes::compute::ValueOp;
  int constant(float4 value)
  {
    GridExpression e;
    e.expression.value = value;
    return add(e);
  }
  int add(GridExpression e)
  {
    phase.expressions.append(e);
    return phase.expressions.size() - 1;
  }
  int op(V op, int a, int b = -1, int c = -1)
  {
    GridExpression e;
    e.expression.op = op;
    e.expression.a = a;
    e.expression.b = b;
    e.expression.c = c;
    return add(e);
  }
  int scalar(float value)
  {
    return constant(float4(value));
  }
  int component(int a, int axis)
  {
    return op(axis == 0 ? V::SeparateX : axis == 1 ? V::SeparateY : V::SeparateZ, a);
  }
  int state(int x, int y)
  {
    GridExpression e;
    e.input = GridInput::State;
    e.offset = int2(x, y);
    e.reflection_mask = 3;
    return add(e);
  }
  int root(int a)
  {
    GridExpression e;
    e.input = GridInput::SquareRoot;
    e.expression.a = a;
    return add(e);
  }
  int flux(int u, int axis, float gravity, float minimum)
  {
    int h = component(u, 0), hu = component(u, 1), hv = component(u, 2);
    int safe_h = op(V::Maximum, h, scalar(minimum));
    int velocity = op(V::Divide, axis == 0 ? hu : hv, safe_h);
    int pressure = op(V::Multiply, scalar(0.5f * gravity), op(V::Multiply, h, h));
    int x = op(V::Multiply, hu, velocity), y = op(V::Multiply, hv, velocity);
    if (axis == 0)
      x = op(V::Add, x, pressure);
    else
      y = op(V::Add, y, pressure);
    return op(V::CombineXYZ, axis == 0 ? hu : hv, x, y);
  }
  int speed(int u, int axis, float gravity, float minimum)
  {
    int h = op(V::Maximum, component(u, 0), scalar(minimum));
    int velocity = op(V::Absolute, op(V::Divide, component(u, axis + 1), h));
    return op(V::Add, velocity, root(op(V::Multiply, scalar(gravity), h)));
  }
  int interface_flux(int a, int b, int axis, float gravity, float minimum)
  {
    int fa = flux(a, axis, gravity, minimum), fb = flux(b, axis, gravity, minimum);
    int alpha = op(V::Maximum, speed(a, axis, gravity, minimum), speed(b, axis, gravity, minimum));
    return op(V::Multiply,
              scalar(0.5f),
              op(V::Subtract, op(V::Add, fa, fb), op(V::Multiply, alpha, op(V::Subtract, b, a))));
  }
};
}  // namespace
GridProgram shallow_water_program(const GridConfig &config, float gravity, float minimum_height)
{
  GridProgram program;
  program.config = config;
  if (!(gravity > 0.0f) || !std::isfinite(gravity) || !(minimum_height > 0.0f) ||
      !std::isfinite(minimum_height))
  {
    return program;
  }
  GridBuilder b;
  int center = b.state(0, 0), left = b.state(-1, 0), right = b.state(1, 0), down = b.state(0, -1),
      up = b.state(0, 1);
  int fx0 = b.interface_flux(left, center, 0, gravity, minimum_height);
  int fx1 = b.interface_flux(center, right, 0, gravity, minimum_height);
  int fy0 = b.interface_flux(down, center, 1, gravity, minimum_height);
  int fy1 = b.interface_flux(center, up, 1, gravity, minimum_height);
  GridExpression dt;
  dt.input = GridInput::DeltaTime;
  int delta = b.add(dt);
  int divergence = b.op(GridBuilder::V::Add,
                        b.op(GridBuilder::V::Subtract, fx1, fx0),
                        b.op(GridBuilder::V::Subtract, fy1, fy0));
  int update = b.op(GridBuilder::V::Subtract,
                    center,
                    b.op(GridBuilder::V::Multiply,
                         b.op(GridBuilder::V::Divide, delta, b.scalar(config.cell_size)),
                         divergence));
  int depth = b.op(GridBuilder::V::Maximum, b.component(update, 0), b.scalar(minimum_height));
  b.phase.output = b.op(
      GridBuilder::V::CombineXYZ, depth, b.component(update, 1), b.component(update, 2));
  b.phase.speed = b.op(GridBuilder::V::Add,
                       b.speed(center, 0, gravity, minimum_height),
                       b.speed(center, 1, gravity, minimum_height));
  program.phases.append(std::move(b.phase));
  return program;
}
}  // namespace blender::draw::compute
