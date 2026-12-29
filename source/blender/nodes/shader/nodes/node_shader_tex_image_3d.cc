/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** @file
 * @ingroup shdnodes
 */

#include "node_shader_util.hh"
#include "node_util.hh"

#include "BKE_main.hh"
#include "BKE_node_runtime.hh"

#include "BLI_path_utils.hh"
#include "BLI_string.hh"

#include "RNA_access.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {

namespace nodes::node_shader_tex_image_3d_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("Vector"_ustr).description("Normalized 3D texture coordinates");
  b.add_output<decl::Color>("Color"_ustr).no_muted_links();
  b.add_output<decl::Float>("Alpha"_ustr).no_muted_links();
}

static void node_init(bNodeTree * /*ntree*/, bNode *node)
{
  node->storage = MEM_new<NodeTexImage3D>(__func__);
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "source", ui::ITEM_R_SPLIT_EMPTY_NAME, "", ICON_NONE);
  layout.prop(ptr, "filepath", ui::ITEM_R_SPLIT_EMPTY_NAME, "", ICON_NONE);
  const int source = RNA_enum_get(ptr, "source");
  if (source == SHD_TEX_IMAGE_3D_ATLAS) {
    ui::Layout &row = layout.row(true);
    row.prop(ptr, "columns", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
    row.prop(ptr, "rows", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  }
  else if (source == SHD_TEX_IMAGE_3D_SEQUENCE) {
    layout.prop(ptr, "slices", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  }
  else if (source == SHD_TEX_IMAGE_3D_VDB) {
    layout.prop(ptr, "grid_name", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  }
  layout.prop(ptr, "interpolation", ui::ITEM_R_SPLIT_EMPTY_NAME, "", ICON_NONE);
  layout.prop(ptr, "extension", ui::ITEM_R_SPLIT_EMPTY_NAME, "", ICON_NONE);
}

static int node_gpu(GPUMaterial *mat,
                    bNode *node,
                    bNodeExecData * /*execdata*/,
                    GPUNodeStack *in,
                    GPUNodeStack *out)
{
  const auto *tex = static_cast<const NodeTexImage3D *>(node->storage);
  char path[FILE_MAX];
  STRNCPY(path, tex->filepath);
  if (BLI_path_is_rel(path)) {
    const bNode *original = node->runtime->original ? node->runtime->original : node;
    const bNodeTree *tree = original->runtime->owner_tree;
    BLI_path_abs(path, tree ? ID_BLEND_PATH_FROM_GLOBAL(&tree->id) :
                              BKE_main_blendfile_path_from_global());
  }

  GPUSamplerState sampler_state = GPUSamplerState::default_sampler();
  if (tex->interpolation == SHD_INTERP_LINEAR) {
    sampler_state.filtering = GPU_SAMPLER_FILTERING_LINEAR;
  }
  if (tex->extension == SHD_IMAGE_EXTENSION_REPEAT) {
    sampler_state.extend_x = GPU_SAMPLER_EXTEND_MODE_REPEAT;
  }
  else if (tex->extension == SHD_IMAGE_EXTENSION_CLIP) {
    sampler_state.extend_x = GPU_SAMPLER_EXTEND_MODE_CLAMP_TO_BORDER;
  }
  sampler_state.extend_yz = sampler_state.extend_x;

  GPUNodeLink *link = GPU_image_3d(mat,
                                   path,
                                   tex->source,
                                   tex->columns,
                                   tex->rows,
                                   tex->slices,
                                   tex->grid_name,
                                   sampler_state);
  return GPU_node_graph_stack_link(
      GPU_material_node_graph(*mat), node, "node_tex_image_3d", in, out, {link});
}

}  // namespace nodes::node_shader_tex_image_3d_cc

void register_node_type_sh_tex_image_3d()
{
  namespace file_ns = nodes::node_shader_tex_image_3d_cc;

  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeTexImage3D"_ustr, SH_NODE_TEX_IMAGE_3D);
  ntype.ui_name = "3D Image Texture";
  ntype.ui_description = "Sample a 3D texture using normalized coordinates";
  ntype.enum_name_legacy = "TEX_IMAGE_3D";
  ntype.nclass = NODE_CLASS_TEXTURE;
  ntype.declare = file_ns::node_declare;
  ntype.draw_buttons = file_ns::node_layout;
  ntype.initfunc = file_ns::node_init;
  bke::node_type_storage(ntype,
                         "NodeTexImage3D",
                         node_free_standard_storage<NodeTexImage3D>,
                         node_copy_standard_storage<NodeTexImage3D>);
  ntype.gpu_fn = file_ns::node_gpu;
  ntype.default_width = bke::NodeWidth::_240;
  bke::node_register_type(ntype);
}

}  // namespace blender
