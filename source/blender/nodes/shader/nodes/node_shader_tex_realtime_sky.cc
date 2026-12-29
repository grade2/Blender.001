/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"
#include "node_util.hh"

#include "BKE_context.hh"
#include "BKE_texture.h"

#include "BLI_utildefines.hh"

#include "RE_engine.h"

#include "RNA_access.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {

namespace nodes::node_shader_tex_realtime_sky_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("Vector"_ustr)
      .default_input_type(NODE_DEFAULT_INPUT_GENERATED)
      .description("Sky sampling direction, using the world view direction by default");
  b.add_input<decl::Vector>("Sun Direction"_ustr)
      .hide_value()
      .description(
          "World-space direction towards the sun. An unconnected or zero vector uses "
          "Sun Elevation and Sun Rotation");
  b.add_output<decl::Color>("Color"_ustr).no_muted_links();
}

static void node_draw(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  const bNode &node = *ptr->data_as<bNode>();
  const bNodeSocket *direction = bke::node_find_socket(node, SOCK_IN, "Sun Direction"_ustr);

  layout.prop(ptr, "quality", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  layout.prop(ptr, "sun_disc", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  if (RNA_boolean_get(ptr, "sun_disc")) {
    ui::Layout &disc = layout.column(true);
    disc.prop(ptr, "sun_size", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
    disc.prop(ptr, "sun_intensity", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  }

  ui::Layout &angles = layout.column(true);
  angles.enabled_set(!(direction->flag & SOCK_IS_LINKED));
  angles.prop(ptr, "sun_elevation", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  angles.prop(ptr, "sun_rotation", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);

  layout.prop(ptr, "altitude", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  ui::Layout &density = layout.column(true);
  density.prop(ptr, "air_density", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  density.prop(ptr, "aerosol_density", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  density.prop(ptr, "ozone_density", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
  layout.prop(ptr, "ground_albedo", ui::ITEM_R_SPLIT_EMPTY_NAME, std::nullopt, ICON_NONE);
}

static bool node_add_ui_poll(const bContext *C)
{
  return world_shader_nodes_poll(C) && STREQ(CTX_data_engine_type(C)->idname, "BLENDER_EEVEE");
}

static void node_init(bNodeTree * /*ntree*/, bNode *node)
{
  NodeTexSky *tex = MEM_new<NodeTexSky>("NodeTexSky");
  BKE_texture_mapping_default(&tex->base.tex_mapping, TEXMAP_TYPE_POINT);
  BKE_texture_colormapping_default(&tex->base.color_mapping);
  tex->sky_model = 1; /* High quality. */
  tex->sun_disc = true;
  tex->sun_size = DEG2RADF(0.545f);
  tex->sun_intensity = 1.0f;
  tex->sun_elevation = DEG2RADF(15.0f);
  tex->sun_rotation = 0.0f;
  tex->altitude = 100.0f;
  tex->air_density = 1.0f;
  tex->aerosol_density = 1.0f;
  tex->ozone_density = 1.0f;
  tex->ground_albedo = 0.3f;
  node->storage = tex;
}

static int node_gpu(GPUMaterial *mat,
                    bNode *node,
                    bNodeExecData * /*execdata*/,
                    GPUNodeStack *in,
                    GPUNodeStack *out)
{
  /* A world group can also be instanced in an object material, where no sky LUTs are bound. */
  if (GPU_material_get_material(mat)) {
    const float4 black(0.0f, 0.0f, 0.0f, 1.0f);
    return GPU_node_graph_link(
        GPU_material_node_graph(*mat), "set_rgba", {GPU_constant(black)}, {&out[0].link});
  }
  node_shader_gpu_default_tex_coord(mat, node, &in[0].link);
  node_shader_gpu_tex_mapping(mat, node, in, out);
  const NodeTexSky *tex = static_cast<const NodeTexSky *>(node->storage);
  XYZ_to_RGB xyz_to_rgb;
  get_XYZ_to_RGB_for_gpu(&xyz_to_rgb);
  return GPU_realtime_sky_link(mat, node, in, out, *tex, xyz_to_rgb.r, xyz_to_rgb.g, xyz_to_rgb.b);
}

}  // namespace nodes::node_shader_tex_realtime_sky_cc

void register_node_type_sh_tex_realtime_sky()
{
  namespace file_ns = nodes::node_shader_tex_realtime_sky_cc;

  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeTexRealtimeSky"_ustr, SH_NODE_TEX_REALTIME_SKY);
  ntype.ui_name = "Realtime Sky Texture";
  ntype.ui_description = "Generate an atmospheric sky with dynamic sunlight and weather in EEVEE";
  ntype.enum_name_legacy = "TEX_REALTIME_SKY";
  ntype.nclass = NODE_CLASS_TEXTURE;
  ntype.declare = file_ns::node_declare;
  ntype.draw_buttons = file_ns::node_draw;
  ntype.add_ui_poll = file_ns::node_add_ui_poll;
  ntype.default_width = bke::NodeWidth::_180;
  ntype.initfunc = file_ns::node_init;
  bke::node_type_storage(ntype,
                         "NodeTexSky",
                         node_free_standard_storage<NodeTexSky>,
                         node_copy_standard_storage<NodeTexSky>);
  ntype.gpu_fn = file_ns::node_gpu;
  bke::node_register_type(ntype);
}

}  // namespace blender
