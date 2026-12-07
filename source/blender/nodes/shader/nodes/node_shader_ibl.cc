/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"

namespace blender {

namespace nodes::node_shader_ibl_cc {

template<bool Reflection> static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("Normal"_ustr)
      .description("World-space normal. Defaults to the surface shading normal")
      .hide_value();
  if constexpr (Reflection) {
    b.add_input<decl::Float>("Roughness"_ustr)
        .default_value(0.5f)
        .min(0.0f)
        .max(1.0f)
        .subtype(PROP_FACTOR);
  }
  b.add_output<decl::Color>("Color"_ustr);
  if constexpr (!Reflection) {
    b.add_output<decl::Color>("World Diffuse"_ustr)
        .description("Sample the world irradiance cache without applying surface color");
  }
}

template<bool Reflection>
static int node_gpu(GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  if (!in[0].link) {
    GPU_link(mat, "world_normals_get", GPU_shading_data(), &in[0].link);
  }
  if constexpr (Reflection) {
    GPU_material_flag_set(mat, GPU_MATFLAG_IBL);
    return GPU_stack_link(
        mat, node, "node_ibl_reflection", in, out, GPU_kernel_globals(), GPU_shading_data());
  }
  if (out[0].hasoutput) {
    GPU_material_flag_set(mat, GPU_MATFLAG_IBL);
    if (!GPU_link(mat,
                  "node_ibl_diffuse",
                  in[0].link,
                  GPU_kernel_globals(),
                  GPU_shading_data(),
                  &out[0].link))
    {
      return false;
    }
  }
  if (out[1].hasoutput) {
    GPU_material_flag_set(mat, GPU_MATFLAG_WORLD_IRRADIANCE);
    return GPU_link(mat,
                    "node_ibl_world_diffuse",
                    in[0].link,
                    GPU_kernel_globals(),
                    GPU_shading_data(),
                    &out[1].link);
  }
  return true;
}

}  // namespace nodes::node_shader_ibl_cc

void register_node_type_sh_ibl_diffuse()
{
  namespace file_ns = nodes::node_shader_ibl_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeIBLDiffuse"_ustr, SH_NODE_IBL_DIFFUSE);
  ntype.ui_name = "Diffuse IBL";
  ntype.ui_description = "Sample diffuse lighting from EEVEE light probes without surface color";
  ntype.enum_name_legacy = "IBL_DIFFUSE";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::node_declare<false>;
  ntype.add_ui_poll = object_eevee_shader_nodes_poll;
  ntype.gpu_fn = file_ns::node_gpu<false>;
  bke::node_register_type(ntype);
}

void register_node_type_sh_ibl_reflection()
{
  namespace file_ns = nodes::node_shader_ibl_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeIBLReflection"_ustr, SH_NODE_IBL_REFLECTION);
  ntype.ui_name = "Reflection IBL";
  ntype.ui_description = "Sample roughness-filtered reflections from EEVEE light probes";
  ntype.enum_name_legacy = "IBL_REFLECTION";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::node_declare<true>;
  ntype.add_ui_poll = object_eevee_shader_nodes_poll;
  ntype.gpu_fn = file_ns::node_gpu<true>;
  bke::node_register_type(ntype);
}

}  // namespace blender
