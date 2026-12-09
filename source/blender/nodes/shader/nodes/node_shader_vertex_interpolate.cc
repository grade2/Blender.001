/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"

namespace blender {

namespace nodes::node_shader_vertex_interpolate_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Float>("Value"_ustr);
  b.add_input<decl::Vector>("Vector"_ustr);
  b.add_output<decl::Float>("Value"_ustr);
  b.add_output<decl::Vector>("Vector"_ustr);
}

static int node_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  const char *functions[] = {"node_vertex_interpolate_float", "node_vertex_interpolate_vector"};
  for (int i = 0; i < 2; i++) {
    if (!out[i].hasoutput) {
      continue;
    }

    /* Keep each GPU call independent, preserving the input socket index for default uniforms. */
    GPUNodeStack input[3] = {};
    input[i] = in[i];
    input[i + 1].end = true;
    if (!GPU_stack_link(mat, node, functions[i], input, nullptr, &out[i].link)) {
      return false;
    }
  }
  return true;
}

}  // namespace nodes::node_shader_vertex_interpolate_cc

void register_node_type_sh_vertex_interpolate()
{
  namespace file_ns = nodes::node_shader_vertex_interpolate_cc;
  static bke::bNodeType ntype;

  sh_node_type_base(&ntype, "ShaderNodeVertexInterpolate"_ustr, SH_NODE_VERTEX_INTERPOLATE);
  ntype.ui_name = "Vertex Interpolate";
  ntype.ui_description =
      "Evaluate supported inputs at mesh vertices and interpolate the results across the surface "
      "(EEVEE only). Unsupported inputs are evaluated per fragment";
  ntype.enum_name_legacy = "VERTEX_INTERPOLATE";
  ntype.nclass = NODE_CLASS_CONVERTER;
  ntype.declare = file_ns::node_declare;
  ntype.add_ui_poll = object_eevee_shader_nodes_poll;
  ntype.gpu_fn = file_ns::node_gpu;
  bke::node_register_type(ntype);
}

}  // namespace blender
