/* SPDX-FileCopyrightText: 2005 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include <algorithm>

#include "node_shader_util.hh"

namespace blender {

namespace nodes::node_shader_geometry_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Position"_ustr);
  b.add_output<decl::Vector>("Normal"_ustr);
  b.add_output<decl::Vector>("Tangent"_ustr);
  b.add_output<decl::Vector>("True Normal"_ustr);
  b.add_output<decl::Vector>("Incoming"_ustr);
  b.add_output<decl::Vector>("Parametric"_ustr);
  b.add_output<decl::Float>("Backfacing"_ustr);
  b.add_output<decl::Float>("Pointiness"_ustr);
  b.add_output<decl::Float>("Random Per Island"_ustr);
  b.add_output<decl::Float>("Geometric Curvature"_ustr, "Curvature"_ustr)
      .description("Signed object-space mesh curvature in EEVEE: positive on convex regions, "
                   "negative on concave regions, zero on flat regions");
  b.add_output<decl::Float>("Fragment Curvature"_ustr)
      .description("Signed curvature estimated from the local variation of the surface shading normal "
                   "in EEVEE");
}

static int node_shader_gpu_geometry(GPUMaterial *mat,
                                    bNode *node,
                                    bNodeExecData * /*execdata*/,
                                    GPUNodeStack *in,
                                    GPUNodeStack *out)
{
  /* HACK: Don't request GPU_MATFLAG_BARYCENTRIC if not used because it will
   * trigger the use of geometry shader (and the performance penalty it implies). */
  if (out[5].hasoutput) {
    GPU_material_flag_set(mat, GPU_MATFLAG_BARYCENTRIC);
  }
  /* Optimization: don't request orco if not needed. */
  GPUNodeLink *orco_link = out[2].hasoutput ? GPU_attribute(mat, CD_ORCO, "") :
                                              GPU_constant(float3(0.0f));

  GPUNodeLink *curvature = out[9].hasoutput ?
                               GPU_attribute(mat, CD_AUTO_FROM_NAME, ".geometry_curvature") :
                               GPU_constant(float4(0.0f));
  GPUNodeStack geometry_outputs[11];
  std::copy_n(out, 10, geometry_outputs);
  geometry_outputs[10] = {};
  geometry_outputs[10].end = true;
  GPUNodeGraph &graph = GPU_material_node_graph(*mat);
  if (!GPU_node_graph_stack_link(graph,
                                 node,
                                 "node_geometry",
                                 in,
                                 geometry_outputs,
                                 {orco_link, GPU_kernel_globals(), GPU_shading_data(), curvature}))
  {
    return false;
  }
  std::copy_n(geometry_outputs, 10, out);
  if (out[10].hasoutput &&
      !GPU_node_graph_link(graph, "node_fragment_curvature", {GPU_shading_data()}, {&out[10].link}))
  {
    return false;
  }

  for (const auto [i, sock] : node->outputs.enumerate()) {
    if (out[i].link) {
      node_shader_gpu_bump_tex_coord(mat, node, &out[i].link);
    }
    /* Normalize some vectors after dFdx/dFdy offsets.
     * This is the case for interpolated, non linear functions.
     * The resulting vector can still be a bit wrong but not as much.
     * (see #70644) */
    if (ELEM(i, 1, 2, 4)) {
      GPU_node_graph_link(graph,
                          "vector_math_normalize",
                          {out[i].link, out[i].link, out[i].link, out[i].link},
                          {&out[i].link, nullptr});
    }
  }

  return true;
}

NODE_SHADER_MATERIALX_BEGIN
#ifdef WITH_MATERIALX
{
  /* NOTE: Some outputs aren't supported by MaterialX. */
  NodeItem res = empty();
  std::string name = socket_out_->identifier;

  if (name == "Position") {
    res = create_node("position", NodeItem::Type::Vector3, {{"space", val(std::string("world"))}});
  }
  else if (name == "Normal") {
    res = create_node("normal", NodeItem::Type::Vector3, {{"space", val(std::string("world"))}});
  }
  else if (ELEM(name, "Tangent", "True Normal")) {
    res = create_node("tangent", NodeItem::Type::Vector3, {{"space", val(std::string("world"))}});
  }
  else {
    res = get_output_default(name, NodeItem::Type::Any);
  }
  return res;
}
#endif
NODE_SHADER_MATERIALX_END

}  // namespace nodes::node_shader_geometry_cc

/* node type definition */
void register_node_type_sh_geometry()
{
  namespace file_ns = nodes::node_shader_geometry_cc;

  static bke::bNodeType ntype;

  sh_node_type_base(&ntype, "ShaderNodeNewGeometry"_ustr, SH_NODE_NEW_GEOMETRY);
  ntype.ui_name = "Geometry";
  ntype.ui_description = "Retrieve geometric information about the current shading point";
  ntype.enum_name_legacy = "NEW_GEOMETRY";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::node_declare;
  ntype.gpu_fn = file_ns::node_shader_gpu_geometry;
  ntype.materialx_fn = file_ns::node_shader_materialx;
  ntype.deduplicate_equal = bke::node_equal_common;
  ntype.deduplicate_hash = bke::node_hash_common;

  bke::node_register_type(ntype);
}

}  // namespace blender
