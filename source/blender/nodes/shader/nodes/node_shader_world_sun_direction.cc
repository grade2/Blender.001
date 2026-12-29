/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"

#include "BKE_context.hh"

#include "BLI_utildefines.hh"

#include "DNA_object_types.h"

#include "RE_engine.h"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {

namespace nodes::node_shader_world_sun_direction_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Direction"_ustr)
      .description("World-space direction of the selected Sun light's local positive Z axis");
}

static void node_draw(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "object", UI_ITEM_NONE, "", ICON_LIGHT_SUN);
}

static bool node_add_ui_poll(const bContext *C)
{
  return world_shader_nodes_poll(C) && STREQ(CTX_data_engine_type(C)->idname, "BLENDER_EEVEE");
}

static int node_shader_gpu(GPUMaterial *mat,
                           bNode *node,
                           bNodeExecData * /*execdata*/,
                           GPUNodeStack *in,
                           GPUNodeStack *out)
{
  /* The inlined tree references evaluated IDs, not the temporary node copies. */
  const Object *sun = node->id && node->id->id_type() == ID_OB ?
                          id_cast<const Object *>(node->id) :
                          nullptr;
  return GPU_node_graph_stack_link(GPU_material_node_graph(*mat),
                                   node,
                                   "node_world_sun_direction",
                                   in,
                                   out,
                                   {GPU_uniform_sun_direction(sun)});
}

NODE_SHADER_MATERIALX_BEGIN
#ifdef WITH_MATERIALX
{
  return get_output_default(socket_out_->identifier, NodeItem::Type::Vector3);
}
#endif
NODE_SHADER_MATERIALX_END

}  // namespace nodes::node_shader_world_sun_direction_cc

void register_node_type_sh_world_sun_direction()
{
  namespace file_ns = nodes::node_shader_world_sun_direction_cc;

  static bke::bNodeType ntype;

  sh_node_type_base(&ntype, "ShaderNodeWorldSunDirection"_ustr, SH_NODE_WORLD_SUN_DIRECTION);
  ntype.ui_name = "World Sun Direction";
  ntype.ui_description = "Read the world-space direction of a Sun light in EEVEE";
  ntype.enum_name_legacy = "WORLD_SUN_DIRECTION";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::node_declare;
  ntype.draw_buttons = file_ns::node_draw;
  ntype.add_ui_poll = file_ns::node_add_ui_poll;
  ntype.gpu_fn = file_ns::node_shader_gpu;
  ntype.materialx_fn = file_ns::node_shader_materialx;

  bke::node_register_type(ntype);
}

}  // namespace blender
