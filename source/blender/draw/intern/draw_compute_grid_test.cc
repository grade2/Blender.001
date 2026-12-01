/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: Apache-2.0 */
#include "../tests/draw_testing.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "draw_compute_grid.hh"
#include "draw_compute_grid_shared.hh"
#include <cmath>

namespace blender::draw {
namespace {
Vector<float4> read_grid(compute::GridRuntime &runtime)
{
  Vector<float4> state(runtime.width() * runtime.height());
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(runtime.state(), state.data());
  return state;
}
}  // namespace
static void test_compute_grid_persistent_reset()
{
  using namespace compute;
  GridProgram p;
  p.config.width = 16;
  p.config.height = 8;
  p.config.max_step = 0.01f;
  GridPhase phase;
  GridExpression state;
  state.input = GridInput::State;
  phase.expressions.append(state);
  GridExpression step;
  step.input = GridInput::DeltaTime;
  phase.expressions.append(step);
  GridExpression add;
  add.expression.op = nodes::compute::ValueOp::Add;
  add.expression.a = 0;
  add.expression.b = 1;
  phase.expressions.append(add);
  phase.output = 2;
  p.phases.append(phase);
  Vector<float4> initial(128, float4(1.0f));
  GridRuntime runtime;
  ASSERT_TRUE(runtime.initialize(p, initial.as_span())) << runtime.error();
  ASSERT_TRUE(runtime.advance(0.02f)) << runtime.error();
  ASSERT_TRUE(runtime.advance(0.01f)) << runtime.error();
  auto actual = read_grid(runtime);
  for (const float4 &value : actual) {
    EXPECT_NEAR(value.x, 1.03f, 1e-5f);
    EXPECT_NEAR(value.w, 1.03f, 1e-5f);
  }
  ComputeGridStatus status{};
  GPU_storagebuf_read(runtime.status(), &status);
  EXPECT_NEAR(status.simulated_time, 0.03f, 1e-6f);
  EXPECT_EQ(status.completed_steps, 3u);
  ASSERT_TRUE(runtime.reset(initial.as_span()));
  actual = read_grid(runtime);
  for (const float4 &value : actual) {
    EXPECT_EQ(value.x, 1.0f);
  }
  GPU_storagebuf_read(runtime.status(), &status);
  EXPECT_EQ(status.completed_steps, 0u);
  EXPECT_EQ(status.simulated_time, 0.0f);
  EXPECT_FALSE(runtime.advance(100.0f));
  actual = read_grid(runtime);
  EXPECT_EQ(actual[0].x, 1.0f);
}
DRAW_TEST(compute_grid_persistent_reset)

static void test_compute_grid_shallow_water_at_rest()
{
  using namespace compute;
  GridConfig cfg;
  cfg.width = 16;
  cfg.height = 16;
  cfg.cell_size = 0.1f;
  cfg.max_step = 0.002f;
  GridProgram p = shallow_water_program(cfg);
  ASSERT_LE(p.phases[0].expressions.size(), 256);
  Vector<float4> initial(256, float4(1.0f, 0.0f, 0.0f, 0.0f));
  GridRuntime runtime;
  ASSERT_TRUE(runtime.initialize(p, initial.as_span())) << runtime.error();
  ASSERT_TRUE(runtime.advance(0.04f)) << runtime.error();
  auto actual = read_grid(runtime);
  for (const float4 &value : actual) {
    EXPECT_NEAR(value.x, 1.0f, 1e-6f);
    EXPECT_NEAR(value.y, 0.0f, 1e-6f);
    EXPECT_NEAR(value.z, 0.0f, 1e-6f);
  }
  ComputeGridStatus status{};
  GPU_storagebuf_read(runtime.status(), &status);
  EXPECT_EQ(status.invalid_values, 0u);
  EXPECT_GT(status.simulated_time, 0.0f);
}
DRAW_TEST(compute_grid_shallow_water_at_rest)

static void test_compute_grid_shallow_water_impulse_conservation()
{
  using namespace compute;
  GridConfig cfg;
  cfg.width = 32;
  cfg.height = 24;
  cfg.cell_size = 0.1f;
  cfg.max_step = 0.002f;
  GridProgram p = shallow_water_program(cfg);
  Vector<float4> initial(cfg.width * cfg.height, float4(1.0f, 0.0f, 0.0f, 0.0f));
  initial[12 * cfg.width + 16].x = 1.25f;
  double initial_mass = 0;
  for (const float4 &value : initial)
    initial_mass += value.x;
  GridRuntime runtime;
  ASSERT_TRUE(runtime.initialize(p, initial.as_span())) << runtime.error();
  ASSERT_TRUE(runtime.advance(0.08f)) << runtime.error();
  auto actual = read_grid(runtime);
  double mass = 0;
  float moving = 0;
  for (const float4 &value : actual) {
    EXPECT_TRUE(std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z));
    EXPECT_GT(value.x, 0.0f);
    mass += value.x;
    moving += std::abs(value.y) + std::abs(value.z);
  }
  EXPECT_NEAR(mass, initial_mass, 0.002);
  EXPECT_GT(moving, 0.001f);
  EXPECT_LT(actual[12 * cfg.width + 16].x, 1.25f);
  ComputeGridStatus status{};
  GPU_storagebuf_read(runtime.status(), &status);
  EXPECT_EQ(status.invalid_values, 0u);
  EXPECT_EQ(status.overflow, 0u);
}
DRAW_TEST(compute_grid_shallow_water_impulse_conservation)
static void test_compute_grid_dynamic_cfl()
{
  using namespace compute;
  GridConfig cfg;
  cfg.width = cfg.height = 8;
  cfg.cell_size = 0.1f;
  cfg.max_step = 0.1f;
  Vector<float4> initial(64, float4(100.0f, 0.0f, 0.0f, 0.0f));
  GridRuntime runtime;
  ASSERT_TRUE(runtime.initialize(shallow_water_program(cfg), initial.as_span()))
      << runtime.error();
  ASSERT_TRUE(runtime.advance(0.05f)) << runtime.error();
  ComputeGridStatus status{};
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(runtime.status(), &status);
  EXPECT_GT(status.step_time, 0.0f);
  EXPECT_LT(status.step_time, 0.001f);
  EXPECT_NEAR(status.step_time, cfg.cfl * cfg.cell_size / (2.0f * std::sqrt(981.0f)), 1e-6f);
  EXPECT_EQ(status.completed_steps, 1u);
  const auto actual = read_grid(runtime);
  for (const float4 &value : actual) {
    EXPECT_NEAR(value.x, 100.0f, 1e-5f);
  }
}
DRAW_TEST(compute_grid_dynamic_cfl)
}  // namespace blender::draw
