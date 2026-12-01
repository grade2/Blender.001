/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_vector.hh"

namespace blender {
struct bNodeTree;
struct Object;
namespace nodes::compute {

/** Values are evaluated per logical input instance, never on the CPU per frame. */
enum class ValueOp : uint32_t {
  Constant,
  Index,
  CopyIndex,
  StableID,
  ParentID,
  Position,
  Add,
  Subtract,
  Multiply,
  Divide,
  Minimum,
  Maximum,
  LessThan,
  GreaterThan,
  Equal,
  Select,
  CombineXYZ,
  SeparateX,
  SeparateY,
  SeparateZ,
  Length,
  Normalize,
  Sine,
  Cosine,
  Floor,
  Absolute,
  Hash,
  BufferRead,
  BufferValid,
  StreamCount,
  StreamCapacity,
  StreamOverflow,
  TimeSeconds,
  Frame,
  CameraPosition,
  CameraDirection,
  ViewportSize,
  NamedAttribute,
  NamedAttributeExists,
};
enum class AttributeType : uint32_t { Float = 0, Int = 1, Boolean = 2, Vector = 3, Color = 4 };
struct AttributeDeclaration {
  std::string name;
  AttributeType type = AttributeType::Float;
};
struct Expression {
  ValueOp op = ValueOp::Constant;
  int a = -1;
  int b = -1;
  int c = -1;
  float4 value = float4(0.0f);
};

enum class Op : uint32_t {
  Current,
  DuplicateCopies,
  Transform,
  Join,
  Delete,
  SelectLOD,
  SetAttribute,
  BufferAllocate,
  BufferFill,
  BufferWrite,
  BufferRead,
  BufferAtomicAdd,
  BufferAtomicMin,
  BufferAtomicMax,
  BufferCompact,
  BufferPrefixSum,
  BufferReduce,
  TransformMatrix,
};
struct Instruction {
  Op op = Op::Current;
  uint32_t src_a = 0;
  uint32_t src_b = 0;
  uint32_t dst = 0;
  /** Expression indices, with -1 meaning the operation's identity/default. */
  int value = -1;
  int translation = -1;
  int rotation = -1;
  int scale = -1;
  int index = -1;
  int matrix = -1;
  int attribute_slot = -1;
  uint32_t geometry_start = 0;
  uint32_t geometry_count = 0;
  uint32_t capacity = 1024;
};
struct GeometrySource {
  Object *object = nullptr;
};
struct MatrixExpression {
  /** Column-major scalar expression indices: column * 4 + row. */
  std::array<int, 16> elements;
};
struct Program {
  Vector<AttributeDeclaration> attributes;
  Vector<Expression> expressions;
  Vector<MatrixExpression> matrices;
  Vector<Instruction> instructions;
  Vector<uint32_t> outputs;
  Vector<uint32_t> capacities;
  Vector<GeometrySource> geometries;
};
struct CompileError {
  std::string node;
  std::string message;
};
struct CompileResult {
  Program program;
  Vector<CompileError> errors;
  bool valid() const
  {
    return errors.is_empty();
  }
};
CompileResult compile(const bNodeTree &tree);

}  // namespace nodes::compute
}  // namespace blender
