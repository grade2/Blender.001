/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "node_compute_grid.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BLI_map.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"
#include "DNA_node_types.h"
#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"
#include "RNA_access.hh"
#include "node_common.h"
#include <cmath>

namespace blender::nodes::compute {
namespace {
class GridCompiler {
 public:
  GridPhase phase;
  Vector<CompileError> errors;
  Map<const bNodeSocket *, int> memo;
  Set<const bNodeSocket *> visiting;
  bool initializer = false;
  int fail(const bNode &n, const char *s)
  {
    errors.append({n.name, s});
    return -1;
  }
  int add(GridExpression e)
  {
    if (phase.expressions.size() >= 256) {
      errors.append({"", "Grid kernel exceeds 256 expressions"});
      return -1;
    }
    phase.expressions.append(e);
    return phase.expressions.size() - 1;
  }
  int constant(float4 v)
  {
    GridExpression e;
    e.expression.value = v;
    return add(e);
  }
  const bNodeSocket *input(const bNode &n, const char *id)
  {
    return n.input_by_identifier(UString(id));
  }
  int in(const bNode &n, const char *id)
  {
    const auto *s = input(n, id);
    return s ? value(*s) : fail(n, "Missing grid input socket");
  }
  int scalar(const bNodeSocket &s)
  {
    switch (s.type) {
      case SOCK_FLOAT:
        return constant(float4(s.default_value_typed<bNodeSocketValueFloat>()->value));
      case SOCK_INT:
        return constant(float4(float(s.default_value_typed<bNodeSocketValueInt>()->value)));
      case SOCK_BOOLEAN:
        return constant(
            float4(s.default_value_typed<bNodeSocketValueBoolean>()->value ? 1.f : 0.f));
      case SOCK_VECTOR: {
        auto *v = s.default_value_typed<bNodeSocketValueVector>();
        return constant(float4(v->value[0], v->value[1], v->value[2], 0.f));
      }
      case SOCK_RGBA:
        return constant(float4(s.default_value_typed<bNodeSocketValueRGBA>()->value));
      default:
        return fail(s.owner_node(), "Grid expressions require numeric sockets");
    }
  }
  int value(const bNodeSocket &s)
  {
    if (s.is_input()) {
      auto linked = s.directly_linked_sockets();
      return linked.is_empty() ? scalar(s) : value(*linked.first());
    }
    if (auto *v = memo.lookup_ptr(&s))
      return *v;
    if (visiting.size() >= 256 || !visiting.add(&s))
      return fail(s.owner_node(), "Cyclic or excessively deep grid expression");
    int v = output(s);
    visiting.remove(&s);
    memo.add(&s, v);
    return v;
  }
  int output(const bNodeSocket &s)
  {
    const bNode &n = s.owner_node();
    if (n.flag & NODE_MUTED)
      return fail(n, "Muted grid nodes must be explicitly bypassed");
    GridExpression e;
    if (STREQ(n.idname, "NodeReroute"))
      return value(*n.input_sockets().first());
    if (STREQ(n.idname, "ComputeNodeGridCoordinates")) {
      e.input = GridInput::Coordinates;
      return add(e);
    }
    if (STREQ(n.idname, "ComputeNodeGridTime")) {
      e.input = STREQ(s.identifier, "Delta Time") ? GridInput::DeltaTime : GridInput::Time;
      return add(e);
    }
    if (STREQ(n.idname, "ComputeNodeGridRead")) {
      if (initializer)
        return fail(n, "Initial state cannot read a previous grid state");
      e.input = GridInput::State;
      e.reflection_mask = uint32_t(n.custom1);
      if (e.reflection_mask > 3)
        return fail(n, "Reflection mask supports X-wall Y component and Y-wall Z component only");
      for (int axis = 0; axis < 2; axis++) {
        const auto *i = input(n, axis == 0 ? "Offset X" : "Offset Y");
        if (!i || i->is_directly_linked())
          return fail(n, "Grid neighbor offsets must be static integers");
        e.offset[axis] = i->default_value_typed<bNodeSocketValueInt>()->value;
        if (std::abs(e.offset[axis]) > 8)
          return fail(n, "Grid neighbor offset exceeds eight cells");
      }
      return add(e);
    }
    if (ELEM(StringRef(n.idname), "ShaderNodeValue", "ShaderNodeRGB"))
      return scalar(s);
    if (STREQ(n.idname, "ShaderNodeCombineXYZ")) {
      e.expression.op = ValueOp::CombineXYZ;
      e.expression.a = in(n, "X");
      e.expression.b = in(n, "Y");
      e.expression.c = in(n, "Z");
      return add(e);
    }
    if (STREQ(n.idname, "ShaderNodeSeparateXYZ")) {
      e.expression.op = STREQ(s.identifier, "X") ? ValueOp::SeparateX :
                        STREQ(s.identifier, "Y") ? ValueOp::SeparateY :
                                                   ValueOp::SeparateZ;
      e.expression.a = value(*n.input_sockets().first());
      return add(e);
    }
    if (STREQ(n.idname, "ShaderNodeMath")) {
      switch (n.custom1) {
        case NODE_MATH_ADD:
          e.expression.op = ValueOp::Add;
          break;
        case NODE_MATH_SUBTRACT:
          e.expression.op = ValueOp::Subtract;
          break;
        case NODE_MATH_MULTIPLY:
          e.expression.op = ValueOp::Multiply;
          break;
        case NODE_MATH_DIVIDE:
          e.expression.op = ValueOp::Divide;
          break;
        case NODE_MATH_MINIMUM:
          e.expression.op = ValueOp::Minimum;
          break;
        case NODE_MATH_MAXIMUM:
          e.expression.op = ValueOp::Maximum;
          break;
        case NODE_MATH_LESS_THAN:
          e.expression.op = ValueOp::LessThan;
          break;
        case NODE_MATH_GREATER_THAN:
          e.expression.op = ValueOp::GreaterThan;
          break;
        case NODE_MATH_SINE:
          e.expression.op = ValueOp::Sine;
          break;
        case NODE_MATH_COSINE:
          e.expression.op = ValueOp::Cosine;
          break;
        case NODE_MATH_ABSOLUTE:
          e.expression.op = ValueOp::Absolute;
          break;
        case NODE_MATH_FLOOR:
          e.expression.op = ValueOp::Floor;
          break;
        case NODE_MATH_SQRT:
          e.input = GridInput::SquareRoot;
          break;
        default:
          return fail(n, "Math operation unsupported in grid kernel");
      }
      e.expression.a = value(*n.input_sockets()[0]);
      e.expression.b = value(*n.input_sockets()[1]);
      int v = add(e);
      if (n.custom2 & SHD_MATH_CLAMP) {
        GridExpression lo;
        lo.expression.op = ValueOp::Maximum;
        lo.expression.a = v;
        lo.expression.b = constant(float4(0.f));
        GridExpression hi;
        hi.expression.op = ValueOp::Minimum;
        hi.expression.a = add(lo);
        hi.expression.b = constant(float4(1.f));
        v = add(hi);
      }
      return v;
    }
    if (STREQ(n.idname, "ShaderNodeVectorMath")) {
      switch (n.custom1) {
        case NODE_VECTOR_MATH_ADD:
          e.expression.op = ValueOp::Add;
          break;
        case NODE_VECTOR_MATH_SUBTRACT:
          e.expression.op = ValueOp::Subtract;
          break;
        case NODE_VECTOR_MATH_MULTIPLY:
        case NODE_VECTOR_MATH_SCALE:
          e.expression.op = ValueOp::Multiply;
          break;
        case NODE_VECTOR_MATH_DIVIDE:
          e.expression.op = ValueOp::Divide;
          break;
        case NODE_VECTOR_MATH_MINIMUM:
          e.expression.op = ValueOp::Minimum;
          break;
        case NODE_VECTOR_MATH_MAXIMUM:
          e.expression.op = ValueOp::Maximum;
          break;
        case NODE_VECTOR_MATH_LENGTH:
          e.expression.op = ValueOp::Length;
          break;
        case NODE_VECTOR_MATH_NORMALIZE:
          e.expression.op = ValueOp::Normalize;
          break;
        default:
          return fail(n, "Vector Math operation unsupported in grid kernel");
      }
      e.expression.a = value(*n.input_sockets()[0]);
      e.expression.b = n.custom1 == NODE_VECTOR_MATH_SCALE ? in(n, "Scale") :
                                                             value(*n.input_sockets()[1]);
      return add(e);
    }
    return fail(n, "Unsupported grid kernel value node");
  }
};

float4 eval_initial(const GridPhase &p, float4 coords)
{
  Vector<float4> v;
  for (const auto &e : p.expressions) {
    auto get = [&](int n) { return n >= 0 && n < v.size() ? v[n] : float4(0.f); };
    float4 a = get(e.expression.a), b = get(e.expression.b), c = get(e.expression.c),
           r = e.expression.value;
    if (e.input == GridInput::Coordinates)
      r = coords;
    else if (e.input == GridInput::Time || e.input == GridInput::DeltaTime)
      r = float4(0.f);
    else if (e.input == GridInput::SquareRoot) {
      for (int i = 0; i < 4; i++)
        r[i] = std::sqrt(std::max(a[i], 0.f));
    }
    else
      switch (e.expression.op) {
        case ValueOp::Constant:
          break;
        case ValueOp::Add:
          r = a + b;
          break;
        case ValueOp::Subtract:
          r = a - b;
          break;
        case ValueOp::Multiply:
          r = a * b;
          break;
        case ValueOp::Divide:
          for (int i = 0; i < 4; i++)
            r[i] = b[i] != 0 ? a[i] / b[i] : 0.f;
          break;
        case ValueOp::Minimum:
          for (int i = 0; i < 4; i++)
            r[i] = std::min(a[i], b[i]);
          break;
        case ValueOp::Maximum:
          for (int i = 0; i < 4; i++)
            r[i] = std::max(a[i], b[i]);
          break;
        case ValueOp::LessThan:
          r = float4(a.x < b.x ? 1.f : 0.f);
          break;
        case ValueOp::GreaterThan:
          r = float4(a.x > b.x ? 1.f : 0.f);
          break;
        case ValueOp::CombineXYZ:
          r = float4(a.x, b.x, c.x, 0.f);
          break;
        case ValueOp::SeparateX:
          r = float4(a.x);
          break;
        case ValueOp::SeparateY:
          r = float4(a.y);
          break;
        case ValueOp::SeparateZ:
          r = float4(a.z);
          break;
        case ValueOp::Sine:
          for (int i = 0; i < 4; i++)
            r[i] = std::sin(a[i]);
          break;
        case ValueOp::Cosine:
          for (int i = 0; i < 4; i++)
            r[i] = std::cos(a[i]);
          break;
        case ValueOp::Absolute:
          for (int i = 0; i < 4; i++)
            r[i] = std::abs(a[i]);
          break;
        case ValueOp::Floor:
          for (int i = 0; i < 4; i++)
            r[i] = std::floor(a[i]);
          break;
        case ValueOp::Length:
          r = float4(std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
          break;
        case ValueOp::Normalize: {
          float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
          r = l > 0 ? float4(a.x / l, a.y / l, a.z / l, 0.f) : float4(0.f);
          break;
        }
        default:
          break;
      }
    v.append(r);
  }
  return p.output >= 0 && p.output < v.size() ? v[p.output] : float4(0.f);
}
}  // namespace

CompileGridResult compile_grid(const bNodeTree &tree)
{
  CompileGridResult result;
  tree.ensure_topology_cache();
  auto roots = tree.nodes_by_type("ComputeNodeGrid"_ustr);
  if (roots.size() != 1) {
    result.errors.append({"", "Grid graph requires exactly one Grid node"});
    return result;
  }
  const bNode &root = *roots.first();
  auto number = [&](const char *name) -> float {
    auto *s = root.input_by_identifier(UString(name));
    if (!s)
      return 0.f;
    if (s->is_directly_linked()) {
      result.errors.append(
          {root.name, std::string(name) + " must be a static grid configuration input"});
      return 0.f;
    }
    if (s->type == SOCK_INT)
      return float(s->default_value_typed<bNodeSocketValueInt>()->value);
    if (s->type == SOCK_BOOLEAN)
      return s->default_value_typed<bNodeSocketValueBoolean>()->value ? 1.f : 0.f;
    return s->default_value_typed<bNodeSocketValueFloat>()->value;
  };
  int width = int(number("Width")), height = int(number("Height"));
  float cell = number("Cell Size"), dt = number("Delta Time");
  if (width < 2 || height < 2 || width > 1024 || height > 1024 || cell <= 0 || dt <= 0 ||
      !std::isfinite(cell) || !std::isfinite(dt))
    result.errors.append({root.name,
                          "Grid dimensions must be 2..1024; Cell Size and Delta Time must be "
                          "positive finite values"});
  result.program.config.width = uint32_t(std::max(width, 2));
  result.program.config.height = uint32_t(std::max(height, 2));
  result.program.config.cell_size = cell;
  result.program.config.max_step = dt;
  result.delta = dt;
  result.paused = number("Paused") != 0;
  result.reset = number("Reset") != 0;
  result.start_frame = int(number("Start Frame"));
  if (!root.id || GS(root.id->name) != ID_NT) {
    result.errors.append({root.name, "Grid requires a kernel node group"});
    return result;
  }
  const auto &kernel = *reinterpret_cast<const bNodeTree *>(root.id);
  if (kernel.type != NTREE_COMPUTE) {
    result.errors.append({root.name, "Grid kernel must be a ComputeNodeTree"});
    return result;
  }
  kernel.ensure_topology_cache();
  const bNode *output = kernel.group_output_node();
  if (!output) {
    result.errors.append({root.name, "Grid kernel requires an active Group Output with State"});
    return result;
  }
  const auto *state = output->input_by_identifier("State"_ustr);
  if (!state)
    for (auto *s : output->input_sockets())
      if (STREQ(s->name, "State")) {
        state = s;
        break;
      }
  if (!state || state->type != SOCK_RGBA) {
    result.errors.append({output->name, "Grid kernel State output must be a Color socket"});
    return result;
  }
  GridCompiler compiler;
  compiler.phase.output = compiler.value(*state);
  for (auto *s : output->input_sockets())
    if (STREQ(s->name, "Speed"))
      compiler.phase.speed = compiler.value(*s);
  result.errors.extend(compiler.errors);
  result.program.phases.append(std::move(compiler.phase));
  auto *initial = root.input_by_identifier("Initial State"_ustr);
  GridCompiler init;
  init.initializer = true;
  if (initial)
    init.phase.output = init.value(*initial);
  else
    init.errors.append({root.name, "Grid Initial State input is missing"});
  result.errors.extend(init.errors);
  if (!result.valid())
    return result;
  result.initial.reserve(width * height);
  for (int y = 0; y < height; y++)
    for (int x = 0; x < width; x++)
      result.initial.append(
          eval_initial(init.phase, float4(float(x), float(y), float(width), float(height))));
  return result;
}
}  // namespace blender::nodes::compute

namespace blender {
namespace {
using namespace nodes;
static bool grid_poll(const bke::bNodeType *, const bNodeTree *t, const char **hint)
{
  if (t->type == NTREE_COMPUTE)
    return true;
  *hint = "Requires Compute Nodes";
  return false;
}
static void grid_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("Width"_ustr).default_value(64).min(2).max(1024);
  b.add_input<decl::Int>("Height"_ustr).default_value(64).min(2).max(1024);
  b.add_input<decl::Float>("Cell Size"_ustr).default_value(.1f).min(.000001f);
  b.add_input<decl::Float>("Delta Time"_ustr).default_value(.005f).min(.000001f);
  b.add_input<decl::Bool>("Paused"_ustr).default_value(false);
  b.add_input<decl::Bool>("Reset"_ustr).default_value(false);
  b.add_input<decl::Int>("Start Frame"_ustr).default_value(1);
  b.add_input<decl::Color>("Initial State"_ustr)
      .default_value(ColorGeometry4f(1.f, 0.f, 0.f, 0.f));
  b.add_output<decl::Custom>("Buffer"_ustr).idname("NodeSocketComputeBuffer");
}
static void read_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("Offset X"_ustr).default_value(0).min(-8).max(8);
  b.add_input<decl::Int>("Offset Y"_ustr).default_value(0).min(-8).max(8);
  b.add_output<decl::Color>("State"_ustr);
}
static void coords_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Position"_ustr);
}
static void time_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Float>("Delta Time"_ustr);
  b.add_output<decl::Float>("Time"_ustr);
}
}  // namespace
void register_compute_grid_nodes()
{
  struct D {
    const char *id;
    const char *name;
    void (*declare)(nodes::NodeDeclarationBuilder &);
  };
  static const D ds[] = {{"ComputeNodeGrid", "Persistent Grid", grid_declare},
                         {"ComputeNodeGridRead", "Read Grid State", read_declare},
                         {"ComputeNodeGridCoordinates", "Grid Coordinates", coords_declare},
                         {"ComputeNodeGridTime", "Grid Time", time_declare}};
  static bke::bNodeType types[4];
  for (int i = 0; i < 4; i++) {
    auto &t = types[i];
    bke::node_type_base_custom(t, ds[i].id, ds[i].name, "", NODE_CLASS_OP_VECTOR);
    t.poll = grid_poll;
    t.declare = ds[i].declare;
    t.rna_ext.srna = RNA_struct_find(ds[i].id);
    BLI_assert(t.rna_ext.srna);
    RNA_struct_blender_type_set(t.rna_ext.srna, &t);
    if (i == 0) {
      t.poll_instance = node_group_poll_instance;
    }
    bke::node_register_type(t);
  }
}
}  // namespace blender
