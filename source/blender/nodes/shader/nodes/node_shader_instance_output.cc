/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"
#include "node_util.hh"

namespace blender::nodes::node_shader_instance_output_cc {

static void input_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("Count"_ustr)
      .min(0)
      .default_value(1)
      .description("Number of instances to draw. This input cannot be linked");
  b.add_output<decl::Float>("Index"_ustr)
      .description("Index of the current instance, starting at zero");
  b.add_output<decl::Float>("Count"_ustr).description("Total number of instances");
}

static void output_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Shader>("Surface"_ustr);
  b.add_input<decl::Vector>("Position"_ustr)
      .description("Absolute world-space position of the current instance");
}

static void input_init(bNodeTree * /*tree*/, bNode *node)
{
  node->storage = MEM_new<NodeShaderInstanceOutputInput>(__func__);
}

static bool input_insert_link(bke::NodeInsertLinkParams &params)
{
  return params.link.tonode != &params.node;
}

static int input_gpu(GPUMaterial *mat, bNode *, bNodeExecData *, GPUNodeStack *, GPUNodeStack *out)
{
  /* Count links are replaced by the shader inliner. */
  return !out[0].hasoutput ||
         GPU_node_graph_link(
             GPU_material_node_graph(*mat), "node_instance_output_index", {}, {&out[0].link});
}

}  // namespace blender::nodes::node_shader_instance_output_cc

namespace blender {

void register_node_type_sh_instance_output()
{
  namespace file_ns = nodes::node_shader_instance_output_cc;

  static bke::bNodeType input_type;
  sh_node_type_base(
      &input_type, "ShaderNodeInstanceOutputInput"_ustr, SH_NODE_INSTANCE_OUTPUT_INPUT);
  input_type.ui_name = "Instance Output Input";
  input_type.ui_description = "Set the instance count and provide the instance index (EEVEE only)";
  input_type.enum_name_legacy = "INSTANCE_OUTPUT_INPUT";
  input_type.nclass = NODE_CLASS_INTERFACE;
  input_type.declare = file_ns::input_declare;
  input_type.initfunc = file_ns::input_init;
  input_type.insert_link = file_ns::input_insert_link;
  input_type.add_ui_poll = object_eevee_shader_nodes_poll;
  input_type.gather_link_search_ops = nullptr;
  input_type.no_muting = true;
  input_type.gpu_fn = file_ns::input_gpu;
  bke::node_type_storage(input_type,
                         "NodeShaderInstanceOutputInput",
                         node_free_standard_storage<NodeShaderInstanceOutputInput>,
                         node_copy_standard_storage<NodeShaderInstanceOutputInput>);
  bke::node_register_type(input_type);

  static bke::bNodeType output_type;
  sh_node_type_base(
      &output_type, "ShaderNodeInstanceOutputOutput"_ustr, SH_NODE_INSTANCE_OUTPUT_OUTPUT);
  output_type.ui_name = "Instance Output";
  output_type.ui_description = "Set the surface and position of each instance (EEVEE only)";
  output_type.enum_name_legacy = "INSTANCE_OUTPUT_OUTPUT";
  output_type.nclass = NODE_CLASS_INTERFACE;
  output_type.declare = file_ns::output_declare;
  output_type.add_ui_poll = object_eevee_shader_nodes_poll;
  output_type.gather_link_search_ops = nullptr;
  output_type.no_muting = true;
  bke::node_register_type(output_type);
}

}  // namespace blender
