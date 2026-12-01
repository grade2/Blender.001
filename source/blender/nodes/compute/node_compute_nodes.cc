/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_node.hh"
#include "BLI_string.hh"
#include "DNA_node_types.h"
#include "NOD_compute.hh"
#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"
#include "RNA_access.hh"
#include "UI_interface_layout.hh"
#include "UI_resources.hh"
#include "node_compute_attribute.hh"

namespace blender {

bool compute_node_type_supported(const bke::bNodeType &type)
{
  const StringRef name(type.idname.c_str());
  return name.startswith("ComputeNode") || ELEM(name,
                                                "ShaderNodeMath",
                                                "ShaderNodeVectorMath",
                                                "ShaderNodeValue",
                                                "ShaderNodeRGB",
                                                "ShaderNodeClamp",
                                                "ShaderNodeMapRange",
                                                "ShaderNodeMix",
                                                "ShaderNodeCombineXYZ",
                                                "ShaderNodeSeparateXYZ",
                                                "FunctionNodeInputVector",
                                                "NodeGroupInput",
                                                "NodeGroupOutput",
                                                "NodeReroute",
                                                "NodeFrame");
}

namespace nodes::compute {

static bool poll(const bke::bNodeType *, const bNodeTree *tree, const char **hint)
{
  if (tree->type == NTREE_COMPUTE) {
    return true;
  }
  *hint = "Requires a compute node tree";
  return false;
}

static void instances_in(NodeDeclarationBuilder &b, UString name = "Instances"_ustr)
{
  b.add_input<decl::Custom>(name).idname("NodeSocketComputeInstances").hide_value();
}
static void instances_out(NodeDeclarationBuilder &b, UString name = "Instances"_ustr)
{
  b.add_output<decl::Custom>(name).idname("NodeSocketComputeInstances");
}
static void buffer_in(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Custom>("Buffer"_ustr).idname("NodeSocketComputeBuffer").hide_value();
}
static void buffer_out(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Custom>("Buffer"_ustr).idname("NodeSocketComputeBuffer");
}
static void capacity(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("Capacity"_ustr).default_value(1024).min(1).max(4096);
}
static void info_outputs(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Int>("Count"_ustr);
  b.add_output<decl::Int>("Capacity"_ustr);
  b.add_output<decl::Bool>("Overflow"_ustr);
}
static void stream_info_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
  info_outputs(b);
}
static void buffer_info_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  info_outputs(b);
}
static void current_declare(NodeDeclarationBuilder &b)
{
  instances_out(b);
}
static void index_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Int>("Index"_ustr);
  b.add_output<decl::Int>("Copy Index"_ustr);
  b.add_output<decl::Int>("Stable ID"_ustr);
  b.add_output<decl::Int>("Parent ID"_ustr);
  b.add_output<decl::Vector>("Position"_ustr);
}
static void duplicate_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
  b.add_input<decl::Int>("Count"_ustr).default_value(1).min(0).max(1048576);
  capacity(b);
  instances_out(b, "Original"_ustr);
  instances_out(b, "Copies"_ustr);
}
static void transform_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
  b.add_input<decl::Vector>("Translation"_ustr).default_value(float3(0.0f));
  b.add_input<decl::Vector>("Rotation"_ustr).subtype(PROP_EULER).default_value(float3(0.0f));
  b.add_input<decl::Vector>("Scale"_ustr).default_value(float3(1.0f));
  instances_out(b);
}
static void join_declare(NodeDeclarationBuilder &b)
{
  instances_in(b, "A"_ustr);
  instances_in(b, "B"_ustr);
  capacity(b);
  instances_out(b);
}
static void delete_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
  b.add_input<decl::Bool>("Selection"_ustr).default_value(true);
  instances_out(b);
}
static void output_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
}
static void attribute_declare(NodeDeclarationBuilder &b)
{
  declare_set_instance_attribute(b);
}
static void named_attribute_declare(NodeDeclarationBuilder &b)
{
  declare_named_instance_attribute(b);
}
static void attribute_buttons(ui::Layout &layout, bContext *, PointerRNA *ptr)
{
  layout.prop(ptr, "data_type", UI_ITEM_NONE, "", ICON_NONE);
}
static void lod_source_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Object>("Object"_ustr);
  b.add_input<decl::Object>("LOD 1"_ustr);
  b.add_input<decl::Object>("LOD 2"_ustr);
  b.add_input<decl::Object>("LOD 3"_ustr);
  b.add_output<decl::Custom>("Geometry"_ustr).idname("NodeSocketComputeGeometry");
}
static void lod_declare(NodeDeclarationBuilder &b)
{
  instances_in(b);
  b.add_input<decl::Custom>("Geometry"_ustr).idname("NodeSocketComputeGeometry").hide_value();
  b.add_input<decl::Int>("LOD"_ustr).min(0).max(31);
  instances_out(b);
}
static void allocate_declare(NodeDeclarationBuilder &b)
{
  capacity(b);
  buffer_out(b);
}
static void fill_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  b.add_input<decl::Color>("Value"_ustr).default_value(ColorGeometry4f(0.0f, 0.0f, 0.0f, 0.0f));
  buffer_out(b);
}
static void write_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  b.add_input<decl::Int>("Index"_ustr).min(0);
  b.add_input<decl::Color>("Value"_ustr).default_value(ColorGeometry4f(0.0f, 0.0f, 0.0f, 0.0f));
  buffer_out(b);
}
static void compact_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  b.add_input<decl::Bool>("Selection"_ustr).default_value(true);
  buffer_out(b);
}
static void buffer_unary_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  buffer_out(b);
}
static void read_declare(NodeDeclarationBuilder &b)
{
  buffer_in(b);
  b.add_input<decl::Int>("Index"_ustr).min(0);
  b.add_output<decl::Color>("Value"_ustr);
  b.add_output<decl::Bool>("Valid"_ustr);
}

}  // namespace nodes::compute

void register_compute_nodes()
{
  using namespace nodes::compute;
  struct Definition {
    const char *id;
    const char *name;
    int node_class;
    void (*declare)(nodes::NodeDeclarationBuilder &);
  };
  static const Definition definitions[] = {
      {"ComputeNodeCurrentInstance", "Current Instance", NODE_CLASS_INPUT, current_declare},
      {"ComputeNodeIndex", "Instance Index", NODE_CLASS_INPUT, index_declare},
      {"ComputeNodeStreamInfo", "Instance Stream Info", NODE_CLASS_INPUT, stream_info_declare},
      {"ComputeNodeBufferInfo", "Buffer Info", NODE_CLASS_INPUT, buffer_info_declare},
      {"ComputeNodeDuplicateInstances",
       "Duplicate Instances",
       NODE_CLASS_OP_VECTOR,
       duplicate_declare},
      {"ComputeNodeTransformInstances",
       "Transform Instances",
       NODE_CLASS_OP_VECTOR,
       transform_declare},
      {"ComputeNodeJoinInstances", "Join Instances", NODE_CLASS_OP_VECTOR, join_declare},
      {"ComputeNodeDeleteInstances", "Delete Instances", NODE_CLASS_OP_VECTOR, delete_declare},
      {"ComputeNodeSetAttribute",
       "Set Instance Attribute",
       NODE_CLASS_OP_VECTOR,
       attribute_declare},
      {"ComputeNodeNamedAttribute",
       "Named Instance Attribute",
       NODE_CLASS_INPUT,
       named_attribute_declare},
      {"ComputeNodeOutput", "Instance Output", NODE_CLASS_OUTPUT, output_declare},
      {"ComputeNodeLODSource", "LOD Source", NODE_CLASS_INPUT, lod_source_declare},
      {"ComputeNodeSelectLOD", "Select Geometry LOD", NODE_CLASS_OP_VECTOR, lod_declare},
      {"ComputeNodeBufferAllocate", "Allocate Buffer", NODE_CLASS_INPUT, allocate_declare},
      {"ComputeNodeBufferFill", "Fill Buffer", NODE_CLASS_OP_VECTOR, fill_declare},
      {"ComputeNodeBufferRead", "Read Buffer", NODE_CLASS_INPUT, read_declare},
      {"ComputeNodeBufferWrite", "Write Buffer", NODE_CLASS_OP_VECTOR, write_declare},
      {"ComputeNodeBufferAtomicAdd", "Atomic Add Buffer", NODE_CLASS_OP_VECTOR, write_declare},
      {"ComputeNodeBufferAtomicMin", "Atomic Minimum Buffer", NODE_CLASS_OP_VECTOR, write_declare},
      {"ComputeNodeBufferAtomicMax", "Atomic Maximum Buffer", NODE_CLASS_OP_VECTOR, write_declare},
      {"ComputeNodeBufferCompact", "Compact Buffer", NODE_CLASS_OP_VECTOR, compact_declare},
      {"ComputeNodeBufferPrefixSum",
       "Prefix Sum Buffer",
       NODE_CLASS_OP_VECTOR,
       buffer_unary_declare},
      {"ComputeNodeBufferReduce", "Reduce Sum Buffer", NODE_CLASS_OP_VECTOR, buffer_unary_declare},
  };
  static bke::bNodeType types[ARRAY_SIZE(definitions)];
  for (int i = 0; i < ARRAY_SIZE(definitions); i++) {
    auto &type = types[i];
    const auto &definition = definitions[i];
    bke::node_type_base_custom(type, definition.id, definition.name, "", definition.node_class);
    type.poll = poll;
    type.declare = definition.declare;
    if (ELEM(StringRef(definition.id), "ComputeNodeSetAttribute", "ComputeNodeNamedAttribute")) {
      type.draw_buttons = attribute_buttons;
    }
    type.rna_ext.srna = RNA_struct_find(definition.id);
    BLI_assert(type.rna_ext.srna != nullptr);
    RNA_struct_blender_type_set(type.rna_ext.srna, &type);
    bke::node_register_type(type);
  }
}

}  // namespace blender
