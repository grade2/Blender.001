/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "BKE_gtest_base.hh"
#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BKE_node_tree_update.hh"
#include "NOD_compute_grid.hh"
#include "testing/testing.h"

namespace blender::nodes::compute::tests {
class ComputeGridCompileTest : public bke::BlenderGTestBase {
 protected:
  Main *main_ = nullptr;
  bNodeTree *tree_ = nullptr;
  void SetUp() override
  {
    main_ = BKE_main_new();
    tree_ = bke::node_tree_add_tree(main_, "Grid Compile Test", "ComputeNodeTree");
  }
  void TearDown() override
  {
    BKE_main_free(main_);
  }
  bNode &node(const char *type)
  {
    return *bke::node_add_node(nullptr, *tree_, UString(type));
  }
};
TEST_F(ComputeGridCompileTest, MissingKernelIsAnExplicitError)
{
  node("ComputeNodeGrid");
  BKE_ntree_update_without_main(*tree_);
  const auto result = compile_grid(*tree_);
  EXPECT_FALSE(result.valid());
  EXPECT_TRUE(result.initial.is_empty());
}
TEST_F(ComputeGridCompileTest, InvalidDimensionsDoNotAllocateInitialState)
{
  auto &grid = node("ComputeNodeGrid");
  tree_->ensure_topology_cache();
  grid.input_by_identifier("Width"_ustr)->default_value_typed<bNodeSocketValueInt>()->value = 0;
  BKE_ntree_update_without_main(*tree_);
  const auto result = compile_grid(*tree_);
  EXPECT_FALSE(result.valid());
  EXPECT_TRUE(result.initial.is_empty());
}
TEST_F(ComputeGridCompileTest, IdentityKernelCompilesVisibleNeighborRead)
{
  auto &grid = node("ComputeNodeGrid");
  auto *kernel = bke::node_tree_add_tree(main_, "Identity Kernel", "ComputeNodeTree");
  kernel->tree_interface.add_socket(
      "State", "", "NodeSocketColor", NODE_INTERFACE_SOCKET_OUTPUT, nullptr);
  auto *output = bke::node_add_node(nullptr, *kernel, "NodeGroupOutput"_ustr);
  auto *read = bke::node_add_node(nullptr, *kernel, "ComputeNodeGridRead"_ustr);
  BKE_ntree_update_without_main(*kernel);
  kernel->ensure_topology_cache();
  bke::node_add_link(*kernel,
                     *read,
                     *read->output_by_identifier("State"_ustr),
                     *output,
                     *output->input_sockets().first());
  grid.id = &kernel->id;
  tree_->ensure_topology_cache();
  grid.input_by_identifier("Width"_ustr)->default_value_typed<bNodeSocketValueInt>()->value = 4;
  grid.input_by_identifier("Height"_ustr)->default_value_typed<bNodeSocketValueInt>()->value = 3;
  BKE_ntree_update_without_main(*kernel);
  BKE_ntree_update_without_main(*tree_);
  const auto result = compile_grid(*tree_);
  ASSERT_TRUE(result.valid());
  ASSERT_EQ(result.program.phases.size(), 1);
  ASSERT_EQ(result.program.phases[0].expressions.size(), 1);
  EXPECT_EQ(result.program.phases[0].expressions[0].input, GridInput::State);
  EXPECT_EQ(result.initial.size(), 12);
  EXPECT_EQ(result.initial[0].x, 1.0f);
}

TEST_F(ComputeGridCompileTest, MultiplePersistentRootsAreRejected)
{
  node("ComputeNodeGrid");
  node("ComputeNodeGrid");
  BKE_ntree_update_without_main(*tree_);
  EXPECT_FALSE(compile_grid(*tree_).valid());
}
}  // namespace blender::nodes::compute::tests
