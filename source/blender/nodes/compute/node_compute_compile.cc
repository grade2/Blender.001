/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <memory>

#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BLI_map.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"
#include "DNA_customdata_types.h"
#include "DNA_node_types.h"
#include "DNA_object_types.h"
#include "NOD_compute_types.hh"
#include "node_compute_attribute.hh"

namespace blender::nodes::compute {
namespace {

struct Context {
  const bNodeTree &tree;
  Context *parent = nullptr;
  const bNode *group = nullptr;
  Map<const bNodeSocket *, int> expressions;
  Map<const bNodeSocket *, int> streams;
  Map<const bNodeSocket *, int> matrices;
  Set<const bNodeSocket *> visiting;
  Vector<std::unique_ptr<Context>> children;
};

class Compiler {
  CompileResult result_;

  int error(const bNode &node, std::string message)
  {
    result_.errors.append({node.name, std::move(message)});
    return -1;
  }
  int attribute_slot(const bNode &node)
  {
    std::string message;
    const auto name = instance_attribute_name(node, message);
    if (!name)
      return error(node, std::move(message));
    if (!instance_attribute_type_valid(node.custom1))
      return error(node, "Unsupported instance attribute data type");
    const auto type = AttributeType(node.custom1);
    for (const int i : result_.program.attributes.index_range()) {
      const auto &attribute = result_.program.attributes[i];
      if (attribute.name != *name)
        continue;
      if (attribute.type != type)
        return error(node, "Conflicting instance attribute data types for '" + *name + "'");
      return i;
    }
    if (result_.program.attributes.size() >= instance_attribute_slot_capacity)
      return error(node, "Compute graph exceeds eight named instance attributes");
    result_.program.attributes.append({*name, type});
    return result_.program.attributes.size() - 1;
  }

  int expression(Expression expression)
  {
    if (result_.program.expressions.size() >= 128) {
      if (result_.errors.is_empty())
        result_.errors.append({"", "Compute graph exceeds the 128-expression dispatch budget"});
      return -1;
    }
    const int index = result_.program.expressions.size();
    result_.program.expressions.append(expression);
    return index;
  }
  int constant(float4 value)
  {
    Expression expr;
    expr.value = value;
    return expression(expr);
  }
  int instruction(Instruction instruction)
  {
    if (result_.program.instructions.size() >= 256) {
      if (result_.errors.is_empty())
        result_.errors.append({"", "Compute graph exceeds the 256-stage dispatch budget"});
      return -1;
    }
    instruction.dst = result_.program.instructions.size();
    result_.program.capacities.append(instruction.capacity);
    result_.program.instructions.append(instruction);
    return instruction.dst;
  }
  const bNodeSocket *input(const bNode &node, UString name)
  {
    const bNodeSocket *socket = node.input_by_identifier(name);
    if (!socket) {
      error(node, "Required input socket is missing: " + name.string());
    }
    return socket;
  }
  const bNodeSocket *linked(const bNodeSocket &socket)
  {
    const auto links = socket.directly_linked_sockets();
    return links.is_empty() ? nullptr : links.first();
  }
  int static_capacity(const bNode &node, uint32_t fallback)
  {
    const bNodeSocket *socket = node.input_by_identifier("Capacity"_ustr);
    if (!socket) {
      return int(fallback);
    }
    if (linked(*socket)) {
      return error(node, "Capacity is a static allocation budget; link the GPU count instead");
    }
    const int value = socket->default_value_typed<bNodeSocketValueInt>()->value;
    if (value < 1 || value > 4096) {
      return error(node, "Capacity must be between 1 and 4096 elements");
    }
    return value;
  }
  /** Enter a unique context per group occurrence, so shared groups don't alias their inputs. */
  Context *group_context(Context &ctx, const bNode &node)
  {
    if (!node.id || GS(node.id->name) != ID_NT) {
      error(node, "Compute group has no node tree");
      return nullptr;
    }
    const bNodeTree *tree = reinterpret_cast<const bNodeTree *>(node.id);
    for (Context *ancestor = &ctx; ancestor; ancestor = ancestor->parent) {
      if (&ancestor->tree == tree) {
        error(node, "Recursive compute node group");
        return nullptr;
      }
    }
    for (auto &child : ctx.children) {
      if (child->group == &node) {
        return child.get();
      }
    }
    tree->ensure_topology_cache();
    ctx.children.append(std::make_unique<Context>(Context{*tree, &ctx, &node}));
    return ctx.children.last().get();
  }
  int group_socket(Context &ctx, const bNodeSocket &socket, bool resource)
  {
    const bNode &node = socket.owner_node();
    if (STREQ(node.idname, "NodeGroupInput")) {
      if (!ctx.parent || !ctx.group) {
        return error(node, "Top-level compute interface input has no value provider");
      }
      const bNodeSocket *parent_input = ctx.group->input_by_identifier(socket.identifier_ustr());
      if (!parent_input) {
        return error(node, "Group input interface is inconsistent");
      }
      return resource ? stream(*ctx.parent, *parent_input) : value(*ctx.parent, *parent_input);
    }
    Context *child = group_context(ctx, node);
    if (!child) {
      return -1;
    }
    for (const bNode *output : child->tree.all_nodes()) {
      if (STREQ(output->idname, "NodeGroupOutput") && (output->flag & NODE_DO_OUTPUT)) {
        const bNodeSocket *group_input = output->input_by_identifier(socket.identifier_ustr());
        if (group_input) {
          return resource ? stream(*child, *group_input) : value(*child, *group_input);
        }
      }
    }
    return error(node, "Compute group has no matching active output");
  }
  int input_value(Context &ctx, const bNode &node, UString name)
  {
    const bNodeSocket *socket = input(node, name);
    return socket ? value(ctx, *socket) : -1;
  }
  int input_stream(Context &ctx, const bNode &node, UString name)
  {
    const bNodeSocket *socket = input(node, name);
    return socket ? stream(ctx, *socket) : -1;
  }

  int unary(ValueOp op, int a)
  {
    Expression e;
    e.op = op;
    e.a = a;
    return expression(e);
  }
  int binary(ValueOp op, int a, int b)
  {
    Expression e;
    e.op = op;
    e.a = a;
    e.b = b;
    return expression(e);
  }
  int clamp_value(int value, int minimum, int maximum)
  {
    return binary(ValueOp::Minimum, binary(ValueOp::Maximum, value, minimum), maximum);
  }
  int mix_value(int factor, int a, int b)
  {
    return binary(
        ValueOp::Add, a, binary(ValueOp::Multiply, binary(ValueOp::Subtract, b, a), factor));
  }

  int value_output(Context &ctx, const bNodeSocket &socket)
  {
    const bNode &node = socket.owner_node();
    if (node.flag & NODE_MUTED)
      return error(node,
                   "Muted nodes are not supported in Compute Nodes; bypass this node explicitly");
    Expression expr;
    if (STREQ(node.idname, "NodeReroute")) {
      return value(ctx, *node.input_sockets().first());
    }
    if (ELEM(StringRef(node.idname), "ComputeNodeGroup", "NodeGroupInput")) {
      return group_socket(ctx, socket, false);
    }
    if (STREQ(node.idname, "ComputeNodeTime")) {
      expr.op = STREQ(socket.identifier, "Seconds") ? ValueOp::TimeSeconds : ValueOp::Frame;
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeCamera")) {
      expr.op = STREQ(socket.identifier, "Position")  ? ValueOp::CameraPosition :
                STREQ(socket.identifier, "Direction") ? ValueOp::CameraDirection :
                                                        ValueOp::ViewportSize;
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeNamedAttribute")) {
      expr.op = STREQ(socket.identifier, "Exists") ? ValueOp::NamedAttributeExists :
                                                     ValueOp::NamedAttribute;
      expr.a = attribute_slot(node);
      if (expr.a < 0)
        return -1;
      expr.value.x = float(node.custom1);
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeIndex")) {
      if (STREQ(socket.identifier, "Index"))
        expr.op = ValueOp::Index;
      else if (STREQ(socket.identifier, "Copy Index"))
        expr.op = ValueOp::CopyIndex;
      else if (STREQ(socket.identifier, "Stable ID"))
        expr.op = ValueOp::StableID;
      else if (STREQ(socket.identifier, "Parent ID"))
        expr.op = ValueOp::ParentID;
      else
        expr.op = ValueOp::Position;
      return expression(expr);
    }
    if (ELEM(StringRef(node.idname), "ComputeNodeStreamInfo", "ComputeNodeBufferInfo")) {
      expr.op = STREQ(socket.identifier, "Count")    ? ValueOp::StreamCount :
                STREQ(socket.identifier, "Capacity") ? ValueOp::StreamCapacity :
                                                       ValueOp::StreamOverflow;
      expr.a = input_stream(ctx,
                            node,
                            STREQ(node.idname, "ComputeNodeBufferInfo") ? "Buffer"_ustr :
                                                                          "Instances"_ustr);
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeBufferRead")) {
      expr.op = STREQ(socket.identifier, "Valid") ? ValueOp::BufferValid : ValueOp::BufferRead;
      expr.a = input_stream(ctx, node, "Buffer"_ustr);
      expr.b = input_value(ctx, node, "Index"_ustr);
      return expression(expr);
    }
    if (ELEM(StringRef(node.idname), "ShaderNodeValue", "ShaderNodeRGB")) {
      return default_value(socket);
    }
    if (STREQ(node.idname, "FunctionNodeInputVector")) {
      if (!node.storage)
        return error(node, "Vector constant has no storage");
      const auto &data = *static_cast<const NodeInputVector *>(node.storage);
      return constant(float4(data.vector[0], data.vector[1], data.vector[2], 0.0f));
    }
    if (STREQ(node.idname, "ShaderNodeCombineXYZ")) {
      expr.op = ValueOp::CombineXYZ;
      expr.a = input_value(ctx, node, "X"_ustr);
      expr.b = input_value(ctx, node, "Y"_ustr);
      expr.c = input_value(ctx, node, "Z"_ustr);
      return expression(expr);
    }
    if (STREQ(node.idname, "ShaderNodeSeparateXYZ")) {
      expr.op = STREQ(socket.identifier, "X") ? ValueOp::SeparateX :
                STREQ(socket.identifier, "Y") ? ValueOp::SeparateY :
                                                ValueOp::SeparateZ;
      expr.a = value(ctx, *node.input_sockets().first());
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeCompare")) {
      if (node.custom1 < 0 || node.custom1 > 2)
        return error(node, "Invalid compute comparison");
      expr.op = node.custom1 == 0 ? ValueOp::Equal :
                node.custom1 == 1 ? ValueOp::LessThan :
                                    ValueOp::GreaterThan;
      expr.a = input_value(ctx, node, "A"_ustr);
      expr.b = input_value(ctx, node, "B"_ustr);
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeSwitch")) {
      expr.op = ValueOp::Select;
      expr.a = input_value(ctx, node, "Switch"_ustr);
      expr.b = input_value(ctx, node, "True"_ustr);
      expr.c = input_value(ctx, node, "False"_ustr);
      return expression(expr);
    }
    if (STREQ(node.idname, "ComputeNodeRandom")) {
      int id = input_value(ctx, node, "ID"_ustr);
      int seed = input_value(ctx, node, "Seed"_ustr);
      int low = input_value(ctx, node, "Min"_ustr);
      int high = input_value(ctx, node, "Max"_ustr);
      int hash = unary(
          ValueOp::Hash,
          binary(ValueOp::Add, id, binary(ValueOp::Multiply, seed, constant(float4(1013.0f)))));
      return mix_value(hash, low, high);
    }
    if (STREQ(node.idname, "ShaderNodeClamp")) {
      int v = input_value(ctx, node, "Value"_ustr);
      int a = input_value(ctx, node, "Min"_ustr);
      int b = input_value(ctx, node, "Max"_ustr);
      if (node.custom1 == NODE_CLAMP_MINMAX)
        return clamp_value(v, a, b);
      if (node.custom1 == NODE_CLAMP_RANGE)
        return clamp_value(v, binary(ValueOp::Minimum, a, b), binary(ValueOp::Maximum, a, b));
      return error(node, "Unsupported Clamp operation");
    }
    if (STREQ(node.idname, "ShaderNodeMapRange")) {
      const auto &storage = *static_cast<const NodeMapRange *>(node.storage);
      const bool vector = storage.data_type == CD_PROP_FLOAT3;
      if (!vector && storage.data_type != CD_PROP_FLOAT)
        return error(node, "Unsupported Map Range data type");
      int v = input_value(ctx, node, vector ? "Vector"_ustr : "Value"_ustr);
      int from_min = input_value(ctx, node, vector ? "From_Min_FLOAT3"_ustr : "From Min"_ustr);
      int from_max = input_value(ctx, node, vector ? "From_Max_FLOAT3"_ustr : "From Max"_ustr);
      int to_min = input_value(ctx, node, vector ? "To_Min_FLOAT3"_ustr : "To Min"_ustr);
      int to_max = input_value(ctx, node, vector ? "To_Max_FLOAT3"_ustr : "To Max"_ustr);
      int zero = constant(float4(0.0f)), one = constant(float4(1.0f));
      int factor = binary(ValueOp::Divide,
                          binary(ValueOp::Subtract, v, from_min),
                          binary(ValueOp::Subtract, from_max, from_min));
      if (storage.interpolation_type == NODE_MAP_RANGE_STEPPED) {
        int steps = input_value(ctx, node, vector ? "Steps_FLOAT3"_ustr : "Steps"_ustr);
        factor = binary(ValueOp::Divide,
                        unary(ValueOp::Floor,
                              binary(ValueOp::Multiply, factor, binary(ValueOp::Add, steps, one))),
                        steps);
      }
      else if (storage.interpolation_type == NODE_MAP_RANGE_SMOOTHSTEP ||
               storage.interpolation_type == NODE_MAP_RANGE_SMOOTHERSTEP)
      {
        factor = clamp_value(factor, zero, one);
        int square = binary(ValueOp::Multiply, factor, factor);
        if (storage.interpolation_type == NODE_MAP_RANGE_SMOOTHSTEP) {
          factor = binary(ValueOp::Multiply,
                          square,
                          binary(ValueOp::Subtract,
                                 constant(float4(3.0f)),
                                 binary(ValueOp::Multiply, constant(float4(2.0f)), factor)));
        }
        else {
          int polynomial = binary(
              ValueOp::Add,
              binary(ValueOp::Multiply,
                     factor,
                     binary(ValueOp::Subtract,
                            binary(ValueOp::Multiply, factor, constant(float4(6.0f))),
                            constant(float4(15.0f)))),
              constant(float4(10.0f)));
          factor = binary(
              ValueOp::Multiply, binary(ValueOp::Multiply, square, factor), polynomial);
        }
      }
      else if (storage.interpolation_type != NODE_MAP_RANGE_LINEAR)
        return error(node, "Unsupported Map Range interpolation");
      int mapped = mix_value(factor, to_min, to_max);
      if (storage.clamp)
        mapped = clamp_value(mapped,
                             binary(ValueOp::Minimum, to_min, to_max),
                             binary(ValueOp::Maximum, to_min, to_max));
      return mapped;
    }
    if (STREQ(node.idname, "ShaderNodeMix")) {
      const auto &storage = *static_cast<const NodeShaderMix *>(node.storage);
      if (!ELEM(storage.data_type, SOCK_FLOAT, SOCK_VECTOR))
        return error(node,
                     "Compute Mix supports Float and Vector; Color blending and Rotation require "
                     "separate lowering");
      bool vector = storage.data_type == SOCK_VECTOR;
      int factor = input_value(ctx,
                               node,
                               vector && storage.factor_mode != NODE_MIX_MODE_UNIFORM ?
                                   "Factor_Vector"_ustr :
                                   "Factor_Float"_ustr);
      if (storage.clamp_factor)
        factor = clamp_value(factor, constant(float4(0.0f)), constant(float4(1.0f)));
      int a = input_value(ctx, node, vector ? "A_Vector"_ustr : "A_Float"_ustr);
      int b = input_value(ctx, node, vector ? "B_Vector"_ustr : "B_Float"_ustr);
      return mix_value(factor, a, b);
    }
    if (STREQ(node.idname, "ShaderNodeMath")) {
      switch (node.custom1) {
        case NODE_MATH_ADD:
          expr.op = ValueOp::Add;
          break;
        case NODE_MATH_SUBTRACT:
          expr.op = ValueOp::Subtract;
          break;
        case NODE_MATH_MULTIPLY:
          expr.op = ValueOp::Multiply;
          break;
        case NODE_MATH_DIVIDE:
          expr.op = ValueOp::Divide;
          break;
        case NODE_MATH_MINIMUM:
          expr.op = ValueOp::Minimum;
          break;
        case NODE_MATH_MAXIMUM:
          expr.op = ValueOp::Maximum;
          break;
        case NODE_MATH_LESS_THAN:
          expr.op = ValueOp::LessThan;
          break;
        case NODE_MATH_GREATER_THAN:
          expr.op = ValueOp::GreaterThan;
          break;
        case NODE_MATH_SINE:
          expr.op = ValueOp::Sine;
          break;
        case NODE_MATH_COSINE:
          expr.op = ValueOp::Cosine;
          break;
        case NODE_MATH_FLOOR:
          expr.op = ValueOp::Floor;
          break;
        case NODE_MATH_ABSOLUTE:
          expr.op = ValueOp::Absolute;
          break;
        default:
          return error(node, "This Math operation is not supported by Compute Nodes");
      }
      expr.a = value(ctx, *node.input_sockets()[0]);
      expr.b = value(ctx, *node.input_sockets()[1]);
      int result = expression(expr);
      if (node.custom2 & SHD_MATH_CLAMP) {
        Expression clamp_min;
        clamp_min.op = ValueOp::Maximum;
        clamp_min.a = result;
        clamp_min.b = constant(float4(0.0f));
        Expression clamp_max;
        clamp_max.op = ValueOp::Minimum;
        clamp_max.a = expression(clamp_min);
        clamp_max.b = constant(float4(1.0f));
        result = expression(clamp_max);
      }
      return result;
    }
    if (STREQ(node.idname, "ShaderNodeVectorMath")) {
      switch (node.custom1) {
        case NODE_VECTOR_MATH_ADD:
          expr.op = ValueOp::Add;
          break;
        case NODE_VECTOR_MATH_SUBTRACT:
          expr.op = ValueOp::Subtract;
          break;
        case NODE_VECTOR_MATH_MULTIPLY:
          expr.op = ValueOp::Multiply;
          break;
        case NODE_VECTOR_MATH_DIVIDE:
          expr.op = ValueOp::Divide;
          break;
        case NODE_VECTOR_MATH_MINIMUM:
          expr.op = ValueOp::Minimum;
          break;
        case NODE_VECTOR_MATH_MAXIMUM:
          expr.op = ValueOp::Maximum;
          break;
        case NODE_VECTOR_MATH_LENGTH:
          expr.op = ValueOp::Length;
          break;
        case NODE_VECTOR_MATH_NORMALIZE:
          expr.op = ValueOp::Normalize;
          break;
        case NODE_VECTOR_MATH_FLOOR:
          expr.op = ValueOp::Floor;
          break;
        case NODE_VECTOR_MATH_ABSOLUTE:
          expr.op = ValueOp::Absolute;
          break;
        case NODE_VECTOR_MATH_SINE:
          expr.op = ValueOp::Sine;
          break;
        case NODE_VECTOR_MATH_COSINE:
          expr.op = ValueOp::Cosine;
          break;
        case NODE_VECTOR_MATH_SCALE:
          expr.op = ValueOp::Multiply;
          break;
        default:
          return error(node, "This Vector Math operation is not supported by Compute Nodes");
      }
      expr.a = value(ctx, *node.input_sockets()[0]);
      expr.b = node.custom1 == NODE_VECTOR_MATH_SCALE ? input_value(ctx, node, "Scale"_ustr) :
                                                        value(ctx, *node.input_sockets()[1]);
      return expression(expr);
    }
    return error(node, "Unsupported compute value node: " + std::string(node.idname));
  }

  int default_value(const bNodeSocket &socket)
  {
    switch (socket.type) {
      case SOCK_FLOAT:
        return constant(float4(socket.default_value_typed<bNodeSocketValueFloat>()->value));
      case SOCK_INT:
        return constant(float4(float(socket.default_value_typed<bNodeSocketValueInt>()->value)));
      case SOCK_BOOLEAN:
        return constant(
            float4(socket.default_value_typed<bNodeSocketValueBoolean>()->value ? 1.0f : 0.0f));
      case SOCK_VECTOR: {
        const auto *data = socket.default_value_typed<bNodeSocketValueVector>();
        return constant(float4(data->value[0], data->value[1], data->value[2], 0.0f));
      }
      case SOCK_RGBA: {
        const auto *data = socket.default_value_typed<bNodeSocketValueRGBA>();
        return constant(float4(data->value));
      }
      default:
        return error(socket.owner_node(), "Socket has no compute numeric value");
    }
  }

  int convert(int index, int from, int to)
  {
    if (index < 0 || from == to)
      return index;
    auto binary = [&](ValueOp op, int a, int b) {
      Expression e;
      e.op = op;
      e.a = a;
      e.b = b;
      return expression(e);
    };
    auto component = [&](ValueOp op) {
      Expression e;
      e.op = op;
      e.a = index;
      return expression(e);
    };
    if (to == SOCK_RGBA) {
      /* Color sockets carry opacity one when converted from scalar or vector values. */
      return binary(ValueOp::Add,
                    binary(ValueOp::Multiply, index, constant(float4(1.0f, 1.0f, 1.0f, 0.0f))),
                    constant(float4(0.0f, 0.0f, 0.0f, 1.0f)));
    }
    if (to == SOCK_BOOLEAN && from == SOCK_VECTOR) {
      Expression length;
      length.op = ValueOp::Length;
      length.a = index;
      return binary(ValueOp::GreaterThan, expression(length), constant(float4(0.0f)));
    }
    if (ELEM(from, SOCK_VECTOR, SOCK_RGBA) && ELEM(to, SOCK_FLOAT, SOCK_INT, SOCK_BOOLEAN)) {
      int x = component(ValueOp::SeparateX), y = component(ValueOp::SeparateY),
          z = component(ValueOp::SeparateZ);
      if (from == SOCK_VECTOR) {
        index = binary(ValueOp::Divide,
                       binary(ValueOp::Add, binary(ValueOp::Add, x, y), z),
                       constant(float4(3.0f)));
      }
      else {
        x = binary(ValueOp::Multiply, x, constant(float4(0.2126f)));
        y = binary(ValueOp::Multiply, y, constant(float4(0.7152f)));
        z = binary(ValueOp::Multiply, z, constant(float4(0.0722f)));
        index = binary(ValueOp::Add, binary(ValueOp::Add, x, y), z);
      }
    }
    if (to == SOCK_INT) {
      Expression abs;
      abs.op = ValueOp::Absolute;
      abs.a = index;
      Expression floor;
      floor.op = ValueOp::Floor;
      floor.a = expression(abs);
      int magnitude = expression(floor);
      Expression select;
      select.op = ValueOp::Select;
      select.a = binary(ValueOp::LessThan, index, constant(float4(0.0f)));
      select.b = binary(ValueOp::Multiply, magnitude, constant(float4(-1.0f)));
      select.c = magnitude;
      return expression(select);
    }
    if (to == SOCK_BOOLEAN) {
      return binary(ValueOp::GreaterThan, index, constant(float4(0.0f)));
    }
    return index;
  }

  int value(Context &ctx, const bNodeSocket &socket)
  {
    if (socket.is_input()) {
      const bNodeSocket *source = linked(socket);
      return source ? convert(value(ctx, *source), source->type, socket.type) :
                      default_value(socket);
    }
    if (const int *cached = ctx.expressions.lookup_ptr(&socket)) {
      return *cached;
    }
    if (ctx.visiting.size() >= 256)
      return error(socket.owner_node(), "Compute graph exceeds the 256-socket traversal depth");
    if (!ctx.visiting.add(&socket)) {
      return error(socket.owner_node(), "Cycle in compute value graph");
    }
    const int index = value_output(ctx, socket);
    ctx.visiting.remove(&socket);
    ctx.expressions.add(&socket, index);
    return index;
  }

  struct GeometryRef {
    Context *context = nullptr;
    const bNode *node = nullptr;
  };
  GeometryRef geometry_source(Context &ctx, const bNodeSocket &socket, int depth = 0)
  {
    const bNode &node = socket.owner_node();
    if (depth > 256) {
      error(node, "Cycle or excessive depth in geometry resource graph");
      return {};
    }
    if (socket.is_input()) {
      const bNodeSocket *source = linked(socket);
      if (!source) {
        error(node, "Geometry resource is not connected");
        return {};
      }
      if (!STREQ(source->idname, socket.idname)) {
        error(node, "Incompatible geometry resource type");
        return {};
      }
      return geometry_source(ctx, *source, depth + 1);
    }
    if (STREQ(node.idname, "ComputeNodeLODSource"))
      return {&ctx, &node};
    if (STREQ(node.idname, "NodeReroute"))
      return geometry_source(ctx, *node.input_sockets().first(), depth + 1);
    if (STREQ(node.idname, "NodeGroupInput") && ctx.parent && ctx.group) {
      if (const bNodeSocket *input = ctx.group->input_by_identifier(socket.identifier_ustr())) {
        return geometry_source(*ctx.parent, *input, depth + 1);
      }
    }
    if (STREQ(node.idname, "ComputeNodeGroup")) {
      if (Context *child = group_context(ctx, node)) {
        for (const bNode *output : child->tree.all_nodes()) {
          if (STREQ(output->idname, "NodeGroupOutput") && (output->flag & NODE_DO_OUTPUT)) {
            if (const bNodeSocket *input = output->input_by_identifier(socket.identifier_ustr())) {
              return geometry_source(*child, *input, depth + 1);
            }
          }
        }
      }
    }
    error(node, "Select Geometry LOD requires a LOD Source through a valid resource path");
    return {};
  }

  int matrix(Context &ctx, const bNodeSocket &socket)
  {
    const bNode &node = socket.owner_node();
    if (socket.type != SOCK_MATRIX)
      return error(node, "Expected a Matrix socket");
    if (ctx.visiting.size() >= 256)
      return error(node, "Matrix graph exceeds traversal budget");
    if (!ctx.visiting.add(&socket))
      return error(node, "Cycle in compute matrix graph");
    int result = -1;
    if (socket.is_input()) {
      if (const bNodeSocket *source = linked(socket)) {
        result = matrix(ctx, *source);
      }
      else {
        MatrixExpression compiled;
        for (int column = 0; column < 4; column++) {
          for (int row = 0; row < 4; row++) {
            compiled.elements[column * 4 + row] = constant(float4(column == row ? 1.0f : 0.0f));
          }
        }
        result = result_.program.matrices.size();
        result_.program.matrices.append(compiled);
      }
    }
    else if (const int *cached = ctx.matrices.lookup_ptr(&socket))
      result = *cached;
    else if (STREQ(node.idname, "NodeReroute"))
      result = matrix(ctx, *node.input_sockets().first());
    else if (STREQ(node.idname, "NodeGroupInput") && ctx.parent && ctx.group) {
      const bNodeSocket *parent_input = ctx.group->input_by_identifier(socket.identifier_ustr());
      result = parent_input ? matrix(*ctx.parent, *parent_input) :
                              error(node, "Missing matrix group input");
    }
    else if (STREQ(node.idname, "ComputeNodeGroup")) {
      if (Context *child = group_context(ctx, node)) {
        for (const bNode *output : child->tree.all_nodes()) {
          if (STREQ(output->idname, "NodeGroupOutput") && (output->flag & NODE_DO_OUTPUT)) {
            if (const bNodeSocket *group_input = output->input_by_identifier(
                    socket.identifier_ustr()))
            {
              result = matrix(*child, *group_input);
              break;
            }
          }
        }
      }
      if (result < 0)
        error(node, "Compute group has no matching active Matrix output");
    }
    else if (STREQ(node.idname, "ComputeNodeComposeMatrix")) {
      MatrixExpression compiled;
      int i = 0;
      for (const bNodeSocket *component : node.input_sockets()) {
        if (i >= 16 || component->type != SOCK_FLOAT)
          break;
        compiled.elements[i++] = value(ctx, *component);
      }
      if (i != 16)
        result = error(node, "Compose Matrix requires sixteen scalar components");
      else {
        result = result_.program.matrices.size();
        result_.program.matrices.append(compiled);
      }
    }
    else
      result = error(node, "Unsupported compute matrix node");
    ctx.visiting.remove(&socket);
    if (!socket.is_input())
      ctx.matrices.add_overwrite(&socket, result);
    return result;
  }

  int stream_output(Context &ctx, const bNodeSocket &socket)
  {
    const bNode &node = socket.owner_node();
    if (node.flag & NODE_MUTED)
      return error(node,
                   "Muted nodes are not supported in Compute Nodes; bypass this node explicitly");
    if (STREQ(node.idname, "NodeReroute")) {
      return stream(ctx, *node.input_sockets().first());
    }
    if (ELEM(StringRef(node.idname), "ComputeNodeGroup", "NodeGroupInput")) {
      return group_socket(ctx, socket, true);
    }
    Instruction stage;
    if (STREQ(node.idname, "ComputeNodeCurrentInstance")) {
      stage.op = Op::Current;
      stage.capacity = 1;
      return instruction(stage);
    }
    if (STREQ(node.idname, "ComputeNodeBufferAllocate")) {
      stage.op = Op::BufferAllocate;
      int capacity = static_capacity(node, 1024);
      if (capacity < 0)
        return -1;
      stage.capacity = capacity;
      return instruction(stage);
    }
    const bool is_buffer = STREQ(socket.idname, "NodeSocketComputeBuffer");
    const int source = input_stream(ctx,
                                    node,
                                    is_buffer ? "Buffer"_ustr :
                                    STREQ(node.idname, "ComputeNodeJoinInstances") ?
                                                "A"_ustr :
                                                "Instances"_ustr);
    if (source < 0)
      return -1;
    stage.src_a = source;
    const int capacity = static_capacity(node, result_.program.capacities[source]);
    if (capacity < 0)
      return -1;
    stage.capacity = capacity;
    if (STREQ(node.idname, "ComputeNodeDuplicateInstances")) {
      if (STREQ(socket.identifier, "Original"))
        return source;
      stage.op = Op::DuplicateCopies;
      stage.value = input_value(ctx, node, "Count"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeTransformInstances")) {
      stage.op = Op::Transform;
      stage.translation = input_value(ctx, node, "Translation"_ustr);
      stage.rotation = input_value(ctx, node, "Rotation"_ustr);
      stage.scale = input_value(ctx, node, "Scale"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeTransformInstancesMatrix")) {
      stage.op = Op::TransformMatrix;
      const bNodeSocket *transform = input(node, "Matrix"_ustr);
      stage.matrix = transform ? matrix(ctx, *transform) : -1;
      if (stage.matrix < 0)
        return -1;
    }
    else if (STREQ(node.idname, "ComputeNodeJoinInstances")) {
      stage.op = Op::Join;
      const int second = input_stream(ctx, node, "B"_ustr);
      if (second < 0)
        return -1;
      stage.src_b = second;
    }
    else if (STREQ(node.idname, "ComputeNodeDeleteInstances")) {
      stage.op = Op::Delete;
      stage.value = input_value(ctx, node, "Selection"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeSetAttribute")) {
      stage.op = Op::SetAttribute;
      stage.attribute_slot = attribute_slot(node);
      if (stage.attribute_slot < 0)
        return -1;
      stage.value = input_value(ctx, node, "Value"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeSelectLOD")) {
      stage.op = Op::SelectLOD;
      stage.value = input_value(ctx, node, "LOD"_ustr);
      const bNodeSocket *geometry = input(node, "Geometry"_ustr);
      GeometryRef source_ref = geometry ? geometry_source(ctx, *geometry) : GeometryRef{};
      if (!source_ref.node)
        return -1;
      const bNode &lod_node = *source_ref.node;
      stage.geometry_start = result_.program.geometries.size();
      bool missing_level = false;
      for (const bNodeSocket *object_socket : lod_node.input_sockets()) {
        if (object_socket->type != SOCK_OBJECT)
          continue;
        if (linked(*object_socket))
          return error(lod_node, "LOD source objects must be static references");
        Object *object = object_socket->default_value_typed<bNodeSocketValueObject>()->value;
        if (!object) {
          missing_level = true;
          continue;
        }
        if (missing_level)
          return error(lod_node,
                       "LOD source mesh levels must be a contiguous prefix starting with Object");
        if (object->type != OB_MESH)
          return error(lod_node, "LOD source must be a mesh object");
        result_.program.geometries.append({object});
        stage.geometry_count++;
      }
      if (!stage.geometry_count)
        return error(lod_node, "LOD Source has no mesh levels");
    }
    else if (STREQ(node.idname, "ComputeNodeBufferFill")) {
      stage.op = Op::BufferFill;
      stage.value = input_value(ctx, node, "Value"_ustr);
    }
    else if (ELEM(StringRef(node.idname),
                  "ComputeNodeBufferWrite",
                  "ComputeNodeBufferAtomicAdd",
                  "ComputeNodeBufferAtomicMin",
                  "ComputeNodeBufferAtomicMax"))
    {
      stage.op = STREQ(node.idname, "ComputeNodeBufferAtomicAdd") ? Op::BufferAtomicAdd :
                 STREQ(node.idname, "ComputeNodeBufferAtomicMin") ? Op::BufferAtomicMin :
                 STREQ(node.idname, "ComputeNodeBufferAtomicMax") ? Op::BufferAtomicMax :
                                                                    Op::BufferWrite;
      stage.index = input_value(ctx, node, "Index"_ustr);
      stage.value = input_value(ctx, node, "Value"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeBufferCompact")) {
      stage.op = Op::BufferCompact;
      stage.value = input_value(ctx, node, "Selection"_ustr);
    }
    else if (STREQ(node.idname, "ComputeNodeBufferPrefixSum")) {
      stage.op = Op::BufferPrefixSum;
    }
    else if (STREQ(node.idname, "ComputeNodeBufferReduce")) {
      stage.op = Op::BufferReduce;
    }
    else
      return error(node, "Unsupported compute resource node: " + std::string(node.idname));
    return instruction(stage);
  }

  int stream(Context &ctx, const bNodeSocket &socket)
  {
    if (socket.is_input()) {
      const bNodeSocket *source = linked(socket);
      if (!source)
        return error(socket.owner_node(),
                     "Required resource is not connected: " + std::string(socket.name));
      if (!STREQ(source->idname, socket.idname))
        return error(socket.owner_node(), "Incompatible compute resource types");
      return stream(ctx, *source);
    }
    if (const int *cached = ctx.streams.lookup_ptr(&socket))
      return *cached;
    if (ctx.visiting.size() >= 256)
      return error(socket.owner_node(), "Compute graph exceeds the 256-socket traversal depth");
    if (!ctx.visiting.add(&socket))
      return error(socket.owner_node(), "Cycle in compute resource graph");
    const int index = stream_output(ctx, socket);
    ctx.visiting.remove(&socket);
    ctx.streams.add(&socket, index);
    return index;
  }

 public:
  CompileResult run(const bNodeTree &tree)
  {
    if (tree.type != NTREE_COMPUTE) {
      result_.errors.append({"", "Expected a ComputeNodeTree"});
      return std::move(result_);
    }
    tree.ensure_topology_cache();
    Context context{tree};
    for (const bNode *node : tree.all_nodes()) {
      if (!STREQ(node->idname, "ComputeNodeOutput"))
        continue;
      const int output = input_stream(context, *node, "Instances"_ustr);
      if (output >= 0)
        result_.program.outputs.append(output);
    }
    if (result_.program.outputs.is_empty() && result_.errors.is_empty() &&
        !tree.nodes_by_type("ComputeNodeGrid"_ustr).is_empty())
    {
      Instruction identity;
      identity.capacity = 1;
      result_.program.outputs.append(instruction(identity));
    }
    if (result_.program.outputs.is_empty())
      result_.errors.append({"", "Compute graph has no connected Instance Output"});
    if (result_.program.expressions.size() > 128)
      result_.errors.append({"", "Compute graph exceeds the 128-expression dispatch budget"});
    if (result_.program.instructions.size() > 256)
      result_.errors.append({"", "Compute graph exceeds the 256-stage dispatch budget"});
    if (result_.program.matrices.size() > 64)
      result_.errors.append({"", "Compute graph exceeds the 64-matrix dispatch budget"});
    uint64_t total_capacity = 0;
    for (uint32_t capacity : result_.program.capacities)
      total_capacity += capacity;
    for (uint32_t root : result_.program.outputs)
      total_capacity += result_.program.capacities[root];
    if (total_capacity > 65536)
      result_.errors.append({"", "Compute graph exceeds the 65536-record storage budget"});
    return std::move(result_);
  }
};
}  // namespace

CompileResult compile(const bNodeTree &tree)
{
  return Compiler().run(tree);
}
}  // namespace blender::nodes::compute
