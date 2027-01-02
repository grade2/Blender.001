/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"
#include "node_util.hh"

#include "BKE_context.hh"

#include "BLI_string.hh"
#include "BLI_utildefines.hh"

#include "DNA_space_types.h"

#include "RE_engine.h"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {

namespace nodes::node_shader_screen_buffer_cc {

NODE_STORAGE_FUNCS(NodeShaderFrameBuffer)

static void read_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("UV"_ustr)
      .default_input_type(NODE_DEFAULT_INPUT_AUTO)
      .description("Normalized coordinates, or the current screen position if unconnected");
  b.add_input<decl::Vector>("Pixel Offset"_ustr)
      .description("Offset in screen buffer pixels along X and Y");
  b.add_output<decl::Color>("Color"_ustr);
  b.add_output<decl::Float>("Value"_ustr).description("Red channel of the sampled pixel");
  b.add_output<decl::Vector>("Vector"_ustr).description("RGB channels of the sampled pixel");
  b.add_output<decl::Float>("Valid"_ustr)
      .description("One if the selected screen buffer frame is available");
  b.add_output<decl::Vector>("Pixel Size"_ustr).description("Size of one pixel in UV coordinates");
  b.add_output<decl::Vector>("Resolution"_ustr).description("Buffer width and height in pixels");
}

static void set_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Color>("Color"_ustr).default_value({0.0f, 0.0f, 0.0f, 1.0f});
  b.add_input<decl::Float>("Value"_ustr);
  b.add_input<decl::Vector>("Vector"_ustr);
}

static void set_update(bNodeTree *tree, bNode *node)
{
  const int type = node_storage(*node).data_type;
  for (bNodeSocket &socket : node->inputs) {
    bke::node_set_socket_availability(*tree, socket, socket.type == type);
  }
}

static void node_init(bNodeTree * /*tree*/, bNode *node)
{
  auto *storage = MEM_new<NodeShaderFrameBuffer>(__func__);
  STRNCPY(storage->buffer_name, "Screen");
  node->storage = storage;
  if (node->type_legacy == SH_NODE_SET_SCREEN_BUFFER) {
    storage->data_type = SOCK_RGBA;
    node->custom1 = 1; /* Full resolution, no probe cache. */
    node->custom2 = 2; /* RGBA16F. */
  }
  else {
    node->custom1 = SHD_INTERP_LINEAR;
  }
}

static void read_draw(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "buffer_name", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "frame_source", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "interpolation", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void set_draw(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  layout.prop(ptr, "buffer_name", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "data_type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "resolution_scale", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "format", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  if (CTX_wm_space_node(C) && world_shader_nodes_poll(C)) {
    layout.prop(ptr, "cache_probe", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  }
}

static int read_gpu(GPUMaterial *mat,
                    bNode *node,
                    bNodeExecData * /*execdata*/,
                    GPUNodeStack *in,
                    GPUNodeStack *out)
{
  const bool linear = node->custom1 == SHD_INTERP_LINEAR;
  const bool previous = node->custom2 == 1;
  return GPU_material_screen_buffer_read(
      mat, node_storage(*node).buffer_name, linear, previous, node, in, out);
}

static int set_gpu(GPUMaterial *mat,
                   bNode *node,
                   bNodeExecData * /*execdata*/,
                   GPUNodeStack *in,
                   GPUNodeStack * /*out*/)
{
  const NodeShaderFrameBuffer &storage = node_storage(*node);
  const char *input = storage.data_type == SOCK_FLOAT ? "Value" :
                      storage.data_type == SOCK_VECTOR ? "Vector" :
                                                         "Color";
  /* The low four bits are the resolution divisors in def_sh_set_screen_buffer. */
  const int divisor = node->custom1 & 0xf;
  const bool cache_probe = (node->custom1 & (1 << 4)) != 0;
  return GPU_material_screen_buffer_write(mat,
                                          storage.buffer_name,
                                          divisor,
                                          node->custom2,
                                          cache_probe,
                                          GPU_node_get_input_link(*node, in, input));
}

static bool node_add_ui_poll(const bContext *C)
{
  const SpaceNode *snode = CTX_wm_space_node(C);
  if (!snode || !STREQ(CTX_data_engine_type(C)->idname, "BLENDER_EEVEE")) {
    return false;
  }
  return world_shader_nodes_poll(C) ||
         (object_shader_nodes_poll(C) && (!snode->id || snode->id->id_type() == ID_MA));
}

static void init_type(bke::bNodeType &ntype)
{
  ntype.initfunc = node_init;
  ntype.add_ui_poll = node_add_ui_poll;
  ntype.default_width = bke::NodeWidth::_180;
  bke::node_type_storage(ntype,
                         "NodeShaderFrameBuffer",
                         node_free_standard_storage<NodeShaderFrameBuffer>,
                         node_copy_standard_storage<NodeShaderFrameBuffer>);
}

}  // namespace nodes::node_shader_screen_buffer_cc

void register_node_type_sh_read_screen_buffer()
{
  namespace file_ns = nodes::node_shader_screen_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeReadScreenBuffer"_ustr, SH_NODE_READ_SCREEN_BUFFER);
  ntype.ui_name = "Read Screen Buffer";
  ntype.ui_description = "Sample a named screen buffer in an EEVEE material or world shader";
  ntype.enum_name_legacy = "READ_SCREEN_BUFFER";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::read_declare;
  ntype.gpu_fn = file_ns::read_gpu;
  ntype.draw_buttons = file_ns::read_draw;
  file_ns::init_type(ntype);
  bke::node_register_type(ntype);
}

void register_node_type_sh_set_screen_buffer()
{
  namespace file_ns = nodes::node_shader_screen_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeSetScreenBuffer"_ustr, SH_NODE_SET_SCREEN_BUFFER);
  ntype.ui_name = "Set Screen Buffer";
  ntype.ui_description = "Write a named screen buffer before shading an EEVEE material or world";
  ntype.enum_name_legacy = "SET_SCREEN_BUFFER";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = file_ns::set_declare;
  ntype.gpu_fn = file_ns::set_gpu;
  ntype.draw_buttons = file_ns::set_draw;
  ntype.updatefunc = file_ns::set_update;
  ntype.no_muting = true;
  file_ns::init_type(ntype);
  bke::node_register_type(ntype);
}

}  // namespace blender
