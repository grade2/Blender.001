/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"

namespace blender {

namespace nodes::node_shader_vertex_sample_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Shading Normal"_ustr);
  b.add_output<decl::Vector>("Geometric Normal"_ustr);
  b.add_input<decl::Float>("Value"_ustr);
  b.add_input<decl::Vector>("Vector"_ustr);
  b.add_output<decl::Float>("Value"_ustr);
  b.add_output<decl::Vector>("Vector"_ustr);
}

static int node_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  if (out[0].hasoutput &&
      !GPU_link(mat,
                "node_vertex_sample_shading_normal",
                GPU_attribute(mat, CD_AUTO_FROM_NAME, ".vertex_sample_shading_normal"),
                &out[0].link))
  {
    return false;
  }
  if (out[1].hasoutput &&
      !GPU_link(mat,
                "node_vertex_sample_geometric_normal",
                GPU_attribute(mat, CD_AUTO_FROM_NAME, ".vertex_sample_geometric_normal"),
                &out[1].link))
  {
    return false;
  }
  const char *functions[] = {"node_vertex_sample_float", "node_vertex_sample_vector"};
  for (int i = 0; i < 2; i++) {
    if (!out[i + 2].hasoutput) {
      continue;
    }
    GPUNodeStack input[3] = {};
    input[i] = in[i];
    input[i + 1].end = true;
    if (!GPU_stack_link(mat, node, functions[i], input, nullptr, &out[i + 2].link)) {
      return false;
    }
  }
  return true;
}

}  // namespace nodes::node_shader_vertex_sample_cc

void register_node_type_sh_vertex_sample()
{
  namespace file_ns = nodes::node_shader_vertex_sample_cc;
  static bke::bNodeType ntype;

  sh_node_type_base(&ntype, "ShaderNodeVertexSample"_ustr, SH_NODE_VERTEX_SAMPLE);
  ntype.ui_name = "Vertex Sample";
  ntype.ui_description =
      "Evaluate Value and Vector at the current mesh vertex or corner, then pass the result to "
      "Vertex Interpolate (EEVEE only). Expression outputs are zero outside supported vertex paths";
  ntype.enum_name_legacy = "VERTEX_SAMPLE";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::node_declare;
  ntype.add_ui_poll = object_eevee_shader_nodes_poll;
  ntype.gpu_fn = file_ns::node_gpu;
  bke::node_register_type(ntype);
}

}  // namespace blender
