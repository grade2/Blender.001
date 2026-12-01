/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <algorithm>
#include <cmath>
#include <string>

#include "MEM_guardedalloc.h"

#include "BLI_string.hh"

#include "BKE_gtest_base.hh"
#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "NOD_compute_types.hh"
#include "NOD_socket.hh"
#include "node_compute_attribute.hh"
#include "testing/testing.h"

namespace blender::nodes::compute::tests {
class ComputeCompileTest : public bke::BlenderGTestBase {
 protected:
  Main *main_ = nullptr;
  bNodeTree *tree_ = nullptr;
  void SetUp() override
  {
    main_ = BKE_main_new();
    tree_ = bke::node_tree_add_tree(main_, "Compute Test", "ComputeNodeTree");
  }
  void TearDown() override
  {
    BKE_main_free(main_);
  }
  bNode &node(UString type)
  {
    return *bke::node_add_node(nullptr, *tree_, type);
  }
  void link(bNode &from, UString output, bNode &to, UString input)
  {
    tree_->ensure_topology_cache();
    bke::node_add_link(
        *tree_, from, *from.output_by_identifier(output), to, *to.input_by_identifier(input));
  }
  std::string compile_errors(const CompileResult &result)
  {
    std::string message;
    for (const CompileError &error : result.errors) {
      message += error.node + ": " + error.message + "\n";
    }
    return message;
  }
  bNode &set_attribute()
  {
    bNode &attribute = node("ComputeNodeSetAttribute"_ustr);
    tree_->ensure_topology_cache();
    auto &name = *attribute.input_by_identifier("Name"_ustr)
                      ->default_value_typed<bNodeSocketValueString>();
    STRNCPY(name.value, "test_attribute");
    return attribute;
  }
  float4 evaluate_value(bNode &source, UString socket)
  {
    bNode &current = node("ComputeNodeCurrentInstance"_ustr);
    bNode &attribute = set_attribute();
    attribute.custom1 = int16_t(InstanceAttributeType::Color);
    update_node_declaration_and_sockets(*tree_, attribute);
    bNode &output = node("ComputeNodeOutput"_ustr);
    link(current, "Instances"_ustr, attribute, "Instances"_ustr);
    link(source, socket, attribute, "Value"_ustr);
    link(attribute, "Instances"_ustr, output, "Instances"_ustr);
    const CompileResult result = compile(*tree_);
    EXPECT_TRUE(result.valid()) << compile_errors(result);
    if (!result.valid())
      return float4(0.0f);
    Vector<float4> values;
    for (const Expression &e : result.program.expressions) {
      float4 a = e.a >= 0 ? values[e.a] : float4(0.0f);
      float4 b = e.b >= 0 ? values[e.b] : float4(0.0f);
      float4 c = e.c >= 0 ? values[e.c] : float4(0.0f);
      float4 v = e.value;
      switch (e.op) {
        case ValueOp::Constant:
          break;
        case ValueOp::Add:
          v = a + b;
          break;
        case ValueOp::Subtract:
          v = a - b;
          break;
        case ValueOp::Multiply:
          v = a * b;
          break;
        case ValueOp::Divide:
          for (int i = 0; i < 4; i++)
            v[i] = b[i] != 0.0f ? a[i] / b[i] : 0.0f;
          break;
        case ValueOp::Minimum:
          for (int i = 0; i < 4; i++)
            v[i] = std::min(a[i], b[i]);
          break;
        case ValueOp::Maximum:
          for (int i = 0; i < 4; i++)
            v[i] = std::max(a[i], b[i]);
          break;
        case ValueOp::Equal:
          v = float4(a.x == b.x ? 1.0f : 0.0f);
          break;
        case ValueOp::LessThan:
          v = float4(a.x < b.x ? 1.0f : 0.0f);
          break;
        case ValueOp::GreaterThan:
          v = float4(a.x > b.x ? 1.0f : 0.0f);
          break;
        case ValueOp::Select:
          v = a.x != 0.0f ? b : c;
          break;
        case ValueOp::SeparateX:
          v = float4(a.x);
          break;
        case ValueOp::SeparateY:
          v = float4(a.y);
          break;
        case ValueOp::SeparateZ:
          v = float4(a.z);
          break;
        case ValueOp::CombineXYZ:
          v = float4(a.x, b.x, c.x, 0.0f);
          break;
        case ValueOp::Length:
          v = float4(std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
          break;
        case ValueOp::Absolute:
          for (int i = 0; i < 4; i++)
            v[i] = std::abs(a[i]);
          break;
        case ValueOp::Floor:
          for (int i = 0; i < 4; i++)
            v[i] = std::floor(a[i]);
          break;
        default:
          ADD_FAILURE() << "Not a constant-expression test";
          return float4(0.0f);
      }
      values.append(v);
    }
    const int target = result.program.instructions.last().value;
    EXPECT_GE(target, 0);
    return target >= 0 ? values[target] : float4(0.0f);
  }
  bNode &boolean_result(bNode &source, UString socket)
  {
    bNode &choose = node("ComputeNodeSwitch"_ustr);
    bke::node_find_socket(choose, SOCK_IN, "True"_ustr)
        ->default_value_typed<bNodeSocketValueFloat>()
        ->value = 2.0f;
    bke::node_find_socket(choose, SOCK_IN, "False"_ustr)
        ->default_value_typed<bNodeSocketValueFloat>()
        ->value = -2.0f;
    link(source, socket, choose, "Switch"_ustr);
    return choose;
  }
};
TEST_F(ComputeCompileTest, SharedSourceAndParallelRoots)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &duplicate = node("ComputeNodeDuplicateInstances"_ustr);
  bNode &first = node("ComputeNodeOutput"_ustr);
  bNode &second = node("ComputeNodeOutput"_ustr);
  link(current, "Instances"_ustr, duplicate, "Instances"_ustr);
  link(duplicate, "Original"_ustr, first, "Instances"_ustr);
  link(duplicate, "Copies"_ustr, second, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_TRUE(result.valid()) << compile_errors(result);
  ASSERT_EQ(result.program.instructions.size(), 2);
  ASSERT_EQ(result.program.outputs.size(), 2);
  EXPECT_EQ(result.program.outputs[0], 0);
  EXPECT_EQ(result.program.outputs[1], 1);
  EXPECT_EQ(result.program.instructions[1].src_a, 0);
  EXPECT_EQ(result.program.instructions[1].op, Op::DuplicateCopies);
}
TEST_F(ComputeCompileTest, ResourceCycleRejected)
{
  bNode &first = node("ComputeNodeTransformInstances"_ustr);
  bNode &second = node("ComputeNodeTransformInstances"_ustr);
  bNode &output = node("ComputeNodeOutput"_ustr);
  link(first, "Instances"_ustr, second, "Instances"_ustr);
  link(second, "Instances"_ustr, first, "Instances"_ustr);
  link(first, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  EXPECT_FALSE(result.valid());
  EXPECT_TRUE(result.program.outputs.is_empty());
}
TEST_F(ComputeCompileTest, MissingOutputAndDynamicAllocationRejected)
{
  EXPECT_FALSE(compile(*tree_).valid());
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &duplicate = node("ComputeNodeDuplicateInstances"_ustr);
  bNode &index = node("ComputeNodeIndex"_ustr);
  bNode &output = node("ComputeNodeOutput"_ustr);
  link(current, "Instances"_ustr, duplicate, "Instances"_ustr);
  link(index, "Index"_ustr, duplicate, "Capacity"_ustr);
  link(duplicate, "Copies"_ustr, output, "Instances"_ustr);
  EXPECT_FALSE(compile(*tree_).valid());
}
TEST_F(ComputeCompileTest, EmptyAttributeNameRejected)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &attribute = node("ComputeNodeSetAttribute"_ustr);
  bNode &output = node("ComputeNodeOutput"_ustr);
  link(current, "Instances"_ustr, attribute, "Instances"_ustr);
  link(attribute, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_FALSE(result.valid());
  EXPECT_NE(compile_errors(result).find("Instance attribute Name must not be empty"),
            std::string::npos);
}
TEST_F(ComputeCompileTest, BufferDependencyPrecedesConsumer)
{
  bNode &allocate = node("ComputeNodeBufferAllocate"_ustr);
  bNode &fill = node("ComputeNodeBufferFill"_ustr);
  bNode &read = node("ComputeNodeBufferRead"_ustr);
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &attribute = set_attribute();
  bNode &output = node("ComputeNodeOutput"_ustr);
  link(allocate, "Buffer"_ustr, fill, "Buffer"_ustr);
  link(fill, "Buffer"_ustr, read, "Buffer"_ustr);
  link(read, "Value"_ustr, attribute, "Value"_ustr);
  link(current, "Instances"_ustr, attribute, "Instances"_ustr);
  link(attribute, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_TRUE(result.valid()) << compile_errors(result);
  ASSERT_EQ(result.program.instructions.size(), 4);
  EXPECT_EQ(result.program.instructions[1].op, Op::BufferAllocate);
  EXPECT_EQ(result.program.instructions[2].op, Op::BufferFill);
  EXPECT_EQ(result.program.instructions[3].op, Op::SetAttribute);
  const auto &expr = result.program.expressions[result.program.instructions[3].value];
  EXPECT_EQ(expr.op, ValueOp::BufferRead);
  EXPECT_EQ(expr.a, 2);
}
TEST_F(ComputeCompileTest, ScalarBasicsReachResourceConsumer)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &attribute = set_attribute();
  bNode &output = node("ComputeNodeOutput"_ustr);
  bNode &compare = node("ComputeNodeCompare"_ustr);
  bNode &choose = node("ComputeNodeSwitch"_ustr);
  bNode &random = node("ComputeNodeRandom"_ustr);
  bNode &clamp = node("ShaderNodeClamp"_ustr);
  link(current, "Instances"_ustr, attribute, "Instances"_ustr);
  link(compare, "Result"_ustr, choose, "Switch"_ustr);
  link(random, "Value"_ustr, choose, "True"_ustr);
  link(choose, "Value"_ustr, clamp, "Value"_ustr);
  link(clamp, "Result"_ustr, attribute, "Value"_ustr);
  link(attribute, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_TRUE(result.valid()) << compile_errors(result);
  bool equal = false, select = false, hash = false;
  for (const Expression &expression : result.program.expressions) {
    equal |= expression.op == ValueOp::Equal;
    select |= expression.op == ValueOp::Select;
    hash |= expression.op == ValueOp::Hash;
  }
  EXPECT_TRUE(equal);
  EXPECT_TRUE(select);
  EXPECT_TRUE(hash);
}

TEST_F(ComputeCompileTest, ScalarMapRangeAndMixCompile)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &attribute = set_attribute();
  bNode &output = node("ComputeNodeOutput"_ustr);
  bNode &range = node("ShaderNodeMapRange"_ustr);
  bNode &mix = node("ShaderNodeMix"_ustr);
  static_cast<NodeShaderMix *>(mix.storage)->data_type = SOCK_FLOAT;
  link(current, "Instances"_ustr, attribute, "Instances"_ustr);
  link(range, "Result"_ustr, mix, "Factor_Float"_ustr);
  link(mix, "Result_Float"_ustr, attribute, "Value"_ustr);
  link(attribute, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  EXPECT_TRUE(result.valid()) << compile_errors(result);
}
TEST_F(ComputeCompileTest, VectorBooleanDoesNotCancelComponents)
{
  bNode &vector = node("ShaderNodeCombineXYZ"_ustr);
  bke::node_find_socket(vector, SOCK_IN, "X"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 1.0f;
  bke::node_find_socket(vector, SOCK_IN, "Y"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = -1.0f;
  bNode &choose = boolean_result(vector, "Vector"_ustr);
  EXPECT_EQ(evaluate_value(choose, "Value"_ustr), float4(2.0f, 2.0f, 2.0f, 1.0f));
}
TEST_F(ComputeCompileTest, NegativeScalarBooleanIsFalse)
{
  bNode &value = node("ShaderNodeValue"_ustr);
  value.outputs.first()->default_value_typed<bNodeSocketValueFloat>()->value = -1.0f;
  bNode &choose = boolean_result(value, "Value"_ustr);
  EXPECT_EQ(evaluate_value(choose, "Value"_ustr), float4(-2.0f, -2.0f, -2.0f, 1.0f));
}
TEST_F(ComputeCompileTest, NegativeColorBooleanIsFalse)
{
  bNode &color = node("ShaderNodeRGB"_ustr);
  auto &v = *color.outputs.first()->default_value_typed<bNodeSocketValueRGBA>();
  v.value[0] = -1.0f;
  v.value[1] = v.value[2] = 0.0f;
  v.value[3] = 1.0f;
  bNode &choose = boolean_result(color, "Color"_ustr);
  EXPECT_EQ(evaluate_value(choose, "Value"_ustr), float4(-2.0f, -2.0f, -2.0f, 1.0f));
}
TEST_F(ComputeCompileTest, ScalarToColorHasOpaqueAlpha)
{
  bNode &value = node("ShaderNodeValue"_ustr);
  value.outputs.first()->default_value_typed<bNodeSocketValueFloat>()->value = 0.25f;
  EXPECT_EQ(evaluate_value(value, "Value"_ustr), float4(0.25f, 0.25f, 0.25f, 1.0f));
}
TEST_F(ComputeCompileTest, VectorToColorHasOpaqueAlpha)
{
  bNode &vector = node("ShaderNodeCombineXYZ"_ustr);
  bke::node_find_socket(vector, SOCK_IN, "X"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 0.25f;
  EXPECT_EQ(evaluate_value(vector, "Vector"_ustr), float4(0.25f, 0.0f, 0.0f, 1.0f));
}
TEST_F(ComputeCompileTest, ClampRangeSortsReversedBounds)
{
  bNode &clamp = node("ShaderNodeClamp"_ustr);
  clamp.custom1 = NODE_CLAMP_RANGE;
  bke::node_find_socket(clamp, SOCK_IN, "Value"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 2.0f;
  bke::node_find_socket(clamp, SOCK_IN, "Min"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 1.0f;
  bke::node_find_socket(clamp, SOCK_IN, "Max"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = -1.0f;
  EXPECT_EQ(evaluate_value(clamp, "Result"_ustr), float4(1.0f));
}
TEST_F(ComputeCompileTest, MixClampsFactorBeforeInterpolation)
{
  bNode &mix = node("ShaderNodeMix"_ustr);
  auto &storage = *static_cast<NodeShaderMix *>(mix.storage);
  storage.data_type = SOCK_FLOAT;
  storage.clamp_factor = true;
  bke::node_find_socket(mix, SOCK_IN, "Factor_Float"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 2.0f;
  bke::node_find_socket(mix, SOCK_IN, "A_Float"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 3.0f;
  bke::node_find_socket(mix, SOCK_IN, "B_Float"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 7.0f;
  EXPECT_EQ(evaluate_value(mix, "Result_Float"_ustr), float4(7.0f, 7.0f, 7.0f, 1.0f));
}
TEST_F(ComputeCompileTest, MatrixComposeKeepsSixteenTypedComponents)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &compose = node("ComputeNodeComposeMatrix"_ustr);
  bNode &transform = node("ComputeNodeTransformInstancesMatrix"_ustr);
  bNode &output = node("ComputeNodeOutput"_ustr);
  bke::node_find_socket(compose, SOCK_IN, "Column 2 Row 1"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 0.3f;
  bke::node_find_socket(compose, SOCK_IN, "Column 4 Row 1"_ustr)
      ->default_value_typed<bNodeSocketValueFloat>()
      ->value = 2.0f;
  link(current, "Instances"_ustr, transform, "Instances"_ustr);
  link(compose, "Matrix"_ustr, transform, "Matrix"_ustr);
  link(transform, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_TRUE(result.valid()) << compile_errors(result);
  ASSERT_EQ(result.program.matrices.size(), 1);
  EXPECT_EQ(result.program.instructions.last().op, Op::TransformMatrix);
  const auto &matrix = result.program.matrices[0];
  EXPECT_EQ(result.program.expressions[matrix.elements[4]].value.x, 0.3f);
  EXPECT_EQ(result.program.expressions[matrix.elements[12]].value.x, 2.0f);
  EXPECT_EQ(result.program.expressions[matrix.elements[15]].value.x, 1.0f);
}
TEST_F(ComputeCompileTest, UnconnectedMatrixInheritsIdentity)
{
  bNode &current = node("ComputeNodeCurrentInstance"_ustr);
  bNode &transform = node("ComputeNodeTransformInstancesMatrix"_ustr);
  bNode &output = node("ComputeNodeOutput"_ustr);
  link(current, "Instances"_ustr, transform, "Instances"_ustr);
  link(transform, "Instances"_ustr, output, "Instances"_ustr);
  const CompileResult result = compile(*tree_);
  ASSERT_TRUE(result.valid()) << compile_errors(result);
  ASSERT_EQ(result.program.matrices.size(), 1);
  for (int column = 0; column < 4; column++) {
    for (int row = 0; row < 4; row++) {
      int expr = result.program.matrices[0].elements[column * 4 + row];
      EXPECT_EQ(result.program.expressions[expr].value.x, column == row ? 1.0f : 0.0f);
    }
  }
}
}  // namespace blender::nodes::compute::tests
