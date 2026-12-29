/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "node_shader_util.hh"
#include "node_util.hh"

#include "BKE_context.hh"

#include "DNA_space_types.h"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {

namespace nodes::node_shader_frame_buffer_cc {

NODE_STORAGE_FUNCS(NodeShaderFrameBuffer)

static void read_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Float>("Initial Value"_ustr).default_value(0.0f);
  b.add_output<decl::Float>("Value"_ustr);
  b.add_input<decl::Vector>("Initial Vector"_ustr).default_value(float3(0.0f));
  b.add_output<decl::Vector>("Vector"_ustr);
  b.add_input<decl::Int>("Index"_ustr).default_value(0);
  b.add_output<decl::Float>("Valid"_ustr);
}

static void set_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Float>("Value"_ustr).default_value(0.0f);
  b.add_input<decl::Vector>("Vector"_ustr).default_value(float3(0.0f));
  b.add_input<decl::Float>("Zone"_ustr)
      .hide_value()
      .description("Connect Index or Count from Instance Output Input if the value does not "
                   "already depend on the zone. This does not change the write index");
}

static void node_update(bNodeTree *tree, bNode *node)
{
  const NodeShaderFrameBuffer &storage = node_storage(*node);
  const bool is_vector = storage.data_type == SHD_FRAME_BUFFER_VECTOR;
  for (bNodeSocket &socket : node->inputs) {
    if (socket.identifier_ustr() == "Zone"_ustr) {
      bke::node_set_socket_availability(*tree, socket, node->custom2 == 1);
      continue;
    }
    const bool available = socket.type == SOCK_INT ?
                               storage.address_mode == SHD_FRAME_BUFFER_INDEX :
                               (socket.type == SOCK_VECTOR) == is_vector;
    bke::node_set_socket_availability(*tree, socket, available);
  }
  for (bNodeSocket &socket : node->outputs) {
    const bool available = socket.identifier_ustr() == "Valid"_ustr ||
                           (socket.type == SOCK_VECTOR) == is_vector;
    bke::node_set_socket_availability(*tree, socket, available);
  }
}

static void node_init(bNodeTree * /*tree*/, bNode *node)
{
  node->storage = MEM_new<NodeShaderFrameBuffer>(__func__);
}

static void buffer_name_draw_buttons(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "buffer_name", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void node_draw_buttons(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  buffer_name_draw_buttons(layout, C, ptr);
  layout.prop(ptr, "domain", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "data_type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void read_draw_buttons(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  node_draw_buttons(layout, C, ptr);
  layout.prop(ptr, "frame_source", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "address_mode", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void vertex_field_draw_buttons(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  buffer_name_draw_buttons(layout, C, ptr);
  layout.prop(ptr, "frame_source", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static GPUNodeLink *integer_input_link(const bNode &node,
                                       GPUNodeStack *in,
                                       const StringRef identifier)
{
  GPUNodeStack &input = GPU_node_get_input(node, in, identifier);
  if (input.link) {
    return input.link;
  }
  /* The legacy CPU stack stores defaults as floats, which can round mesh point IDs. */
  const bNodeSocket &socket = *node.input_by_identifier(UString(identifier));
  return GPU_constant(socket.default_value_typed<bNodeSocketValueInt>()->value);
}

static int frame_buffer_read_slot(GPUMaterial *mat, const bNode &node, GPUFrameBufferStateType type)
{
  const bool is_instance = node.type_legacy == SH_NODE_READ_FRAME_BUFFER && node.custom2 == 1;
  const int slot = GPU_material_frame_buffer_register(
      mat, node_storage(node).buffer_name, type, false, is_instance);
  /* Encode current-frame reads below -1, leaving -1 available as the invalid slot. */
  return node.custom1 == 1 ? -slot - 2 : slot;
}

static int read_gpu(GPUMaterial *mat,
                    bNode *node,
                    bNodeExecData * /*execdata*/,
                    GPUNodeStack *in,
                    GPUNodeStack *out)
{
  const NodeShaderFrameBuffer &storage = node_storage(*node);
  const bool is_vector = storage.data_type == SHD_FRAME_BUFFER_VECTOR;
  const GPUFrameBufferStateType type = is_vector ? GPUFrameBufferStateType::Vector :
                                                  GPUFrameBufferStateType::Float;
  const int slot = frame_buffer_read_slot(mat, *node, type);
  const int mode = storage.address_mode;
  const int current_index = 0;
  GPUNodeLink *index = mode == SHD_FRAME_BUFFER_INDEX ?
                           integer_input_link(*node, in, "Index") :
                           GPU_constant(current_index);
  /* Code generation assigns the read ID after collecting all live read nodes. */
  const int read_id = -1;
  if (!GPU_node_graph_link(GPU_material_node_graph(*mat),
                           is_vector ? "node_material_buffer_read_vector" : "node_material_buffer_read",
                           {GPU_node_get_input_link(*node, in, is_vector ? "Initial Vector" : "Initial Value"),
                            GPU_constant(slot),
                            GPU_constant(mode),
                            index,
                            GPU_constant(read_id),
                            GPU_kernel_globals(),
                            GPU_shading_data()},
                           {&GPU_node_get_output(*node, out, is_vector ? "Vector" : "Value").link,
                            &GPU_node_get_output(*node, out, "Valid").link}))
  {
    return false;
  }
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  return true;
}

static int set_gpu(GPUMaterial *mat,
                   bNode *node,
                   bNodeExecData * /*execdata*/,
                   GPUNodeStack *in,
                   GPUNodeStack * /*out*/)
{
  const NodeShaderFrameBuffer &storage = node_storage(*node);
  const bool is_vector = storage.data_type == SHD_FRAME_BUFFER_VECTOR;
  const GPUFrameBufferStateType type = is_vector ? GPUFrameBufferStateType::Vector :
                                                  GPUFrameBufferStateType::Float;
  const int slot = GPU_material_frame_buffer_register(
      mat, storage.buffer_name, type, true, node->custom2 == 1);
  GPUNodeLink *outlink = nullptr;
  if (!GPU_node_graph_link(GPU_material_node_graph(*mat),
                           is_vector ? "node_material_buffer_write_vector" : "node_material_buffer_write",
                           {GPU_node_get_input_link(*node, in, is_vector ? "Vector" : "Value"),
                            GPU_constant(slot),
                            GPU_kernel_globals(),
                            GPU_shading_data()},
                           {&outlink}))
  {
    return false;
  }
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  GPU_material_frame_buffer_add_write(mat, outlink);
  return true;
}

static void vertex_info_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Int>("Vertex Index"_ustr);
  b.add_output<decl::Int>("Vertex Count"_ustr);
}

static int vertex_info_gpu(GPUMaterial *mat,
                           bNode *node,
                           bNodeExecData * /*execdata*/,
                           GPUNodeStack * /*in*/,
                           GPUNodeStack *out)
{
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  GPU_material_flag_set(mat, GPU_MATFLAG_VERTEX_TOPOLOGY);
  return GPU_node_graph_link(GPU_material_node_graph(*mat),
                             "node_material_buffer_vertex_info",
                             {GPU_kernel_globals(),
                              GPU_shading_data()},
                             {&GPU_node_get_output(*node, out, "Vertex Index").link,
                              &GPU_node_get_output(*node, out, "Vertex Count").link});
}

static void vertex_neighbor_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("Vertex Index"_ustr).default_value(0);
  b.add_input<decl::Int>("Neighbor Ordinal"_ustr).default_value(0);
  b.add_output<decl::Int>("Neighbor Index"_ustr);
  b.add_output<decl::Int>("Neighbor Count"_ustr);
  b.add_output<decl::Float>("Valid"_ustr);
}

static int vertex_neighbor_gpu(GPUMaterial *mat,
                               bNode *node,
                               bNodeExecData * /*execdata*/,
                               GPUNodeStack *in,
                               GPUNodeStack *out)
{
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  GPU_material_flag_set(mat, GPU_MATFLAG_VERTEX_TOPOLOGY);
  return GPU_node_graph_link(GPU_material_node_graph(*mat),
                             "node_material_buffer_neighbor",
                             {integer_input_link(*node, in, "Vertex Index"),
                              integer_input_link(*node, in, "Neighbor Ordinal"),
                              GPU_kernel_globals(),
                              GPU_shading_data()},
                             {&GPU_node_get_output(*node, out, "Neighbor Index").link,
                              &GPU_node_get_output(*node, out, "Neighbor Count").link,
                              &GPU_node_get_output(*node, out, "Valid").link});
}

static void vertex_field_statistics_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Float>("Min"_ustr);
  b.add_output<decl::Float>("Max"_ustr);
  b.add_output<decl::Float>("Mean"_ustr);
  b.add_output<decl::Int>("Count"_ustr);
  b.add_output<decl::Float>("Valid"_ustr);
}

static void vertex_field_neighborhood_declare(NodeDeclarationBuilder &b)
{
  vertex_field_statistics_declare(b);
  b.add_output<decl::Float>("Difference Sum"_ustr);
}

static int vertex_field_statistics_gpu(GPUMaterial *mat,
                                       bNode *node,
                                       bNodeExecData * /*execdata*/,
                                       GPUNodeStack * /*in*/,
                                       GPUNodeStack *out)
{
  const int slot = frame_buffer_read_slot(mat, *node, GPUFrameBufferStateType::Float);
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  return GPU_node_graph_link(GPU_material_node_graph(*mat),
                             "node_material_buffer_statistics",
                             {GPU_constant(slot),
                              GPU_kernel_globals(),
                              GPU_shading_data()},
                             {&GPU_node_get_output(*node, out, "Min").link,
                              &GPU_node_get_output(*node, out, "Max").link,
                              &GPU_node_get_output(*node, out, "Mean").link,
                              &GPU_node_get_output(*node, out, "Count").link,
                              &GPU_node_get_output(*node, out, "Valid").link});
}

static int vertex_field_neighborhood_gpu(GPUMaterial *mat,
                                         bNode *node,
                                         bNodeExecData * /*execdata*/,
                                         GPUNodeStack * /*in*/,
                                         GPUNodeStack *out)
{
  const int slot = frame_buffer_read_slot(mat, *node, GPUFrameBufferStateType::Float);
  const int read_id = -1;
  GPU_material_flag_set(mat, GPU_MATFLAG_FRAME_BUFFER);
  return GPU_node_graph_link(GPU_material_node_graph(*mat),
                             "node_material_buffer_neighborhood",
                             {GPU_constant(slot),
                              GPU_constant(read_id),
                              GPU_kernel_globals(),
                              GPU_shading_data()},
                             {&GPU_node_get_output(*node, out, "Min").link,
                              &GPU_node_get_output(*node, out, "Max").link,
                              &GPU_node_get_output(*node, out, "Mean").link,
                              &GPU_node_get_output(*node, out, "Count").link,
                              &GPU_node_get_output(*node, out, "Valid").link,
                              &GPU_node_get_output(*node, out, "Difference Sum").link});
}

static bool node_add_ui_poll(const bContext *C)
{
  const SpaceNode *snode = CTX_wm_space_node(C);
  return snode && (!snode->id || snode->id->id_type() == ID_MA) &&
         object_eevee_shader_nodes_poll(C);
}

static void init_buffer_storage_type(bke::bNodeType &ntype)
{
  ntype.add_ui_poll = node_add_ui_poll;
  ntype.draw_buttons = vertex_field_draw_buttons;
  ntype.initfunc = node_init;
  bke::node_type_storage(ntype,
                         "NodeShaderFrameBuffer",
                         node_free_standard_storage<NodeShaderFrameBuffer>,
                         node_copy_standard_storage<NodeShaderFrameBuffer>);
}

static void init_type(bke::bNodeType &ntype)
{
  init_buffer_storage_type(ntype);
  ntype.draw_buttons = node_draw_buttons;
  ntype.updatefunc = node_update;
}

}  // namespace nodes::node_shader_frame_buffer_cc

void register_node_type_sh_read_frame_buffer()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeReadFrameBuffer"_ustr, SH_NODE_READ_FRAME_BUFFER);
  ntype.ui_name = "Read Frame Buffer";
  ntype.ui_description = "Read a named value from the selected frame, or use the initial value";
  ntype.enum_name_legacy = "READ_FRAME_BUFFER";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::read_declare;
  ntype.gpu_fn = file_ns::read_gpu;
  file_ns::init_type(ntype);
  ntype.draw_buttons = file_ns::read_draw_buttons;
  bke::node_register_type(ntype);
}

void register_node_type_sh_set_frame_buffer()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeSetFrameBuffer"_ustr, SH_NODE_SET_FRAME_BUFFER);
  ntype.ui_name = "Set Frame Buffer";
  ntype.ui_description = "Store a named value at the current vertex or instance";
  ntype.enum_name_legacy = "SET_FRAME_BUFFER";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = file_ns::set_declare;
  ntype.gpu_fn = file_ns::set_gpu;
  ntype.no_muting = true;
  file_ns::init_type(ntype);
  bke::node_register_type(ntype);
}

void register_node_type_sh_vertex_info()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeVertexInfo"_ustr, SH_NODE_VERTEX_INFO);
  ntype.ui_name = "Vertex Info";
  ntype.ui_description = "Evaluated mesh point index and count; indices reset when topology changes";
  ntype.enum_name_legacy = "VERTEX_INFO";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.add_ui_poll = file_ns::node_add_ui_poll;
  ntype.declare = file_ns::vertex_info_declare;
  ntype.gpu_fn = file_ns::vertex_info_gpu;
  bke::node_register_type(ntype);
}

void register_node_type_sh_vertex_neighbor()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeVertexNeighbor"_ustr, SH_NODE_VERTEX_NEIGHBOR);
  ntype.ui_name = "Vertex Neighbor";
  ntype.ui_description = "Find unique edge-connected mesh points sorted by point index";
  ntype.enum_name_legacy = "VERTEX_NEIGHBOR";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.add_ui_poll = file_ns::node_add_ui_poll;
  ntype.declare = file_ns::vertex_neighbor_declare;
  ntype.gpu_fn = file_ns::vertex_neighbor_gpu;
  bke::node_register_type(ntype);
}

void register_node_type_sh_vertex_field_statistics()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(
      &ntype, "ShaderNodeVertexFieldStatistics"_ustr, SH_NODE_VERTEX_FIELD_STATISTICS);
  ntype.ui_name = "Vertex Field Statistics";
  ntype.ui_description = "Summarize valid values in a named float buffer from the selected frame";
  ntype.enum_name_legacy = "VERTEX_FIELD_STATISTICS";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::vertex_field_statistics_declare;
  ntype.gpu_fn = file_ns::vertex_field_statistics_gpu;
  file_ns::init_buffer_storage_type(ntype);
  bke::node_register_type(ntype);
}

void register_node_type_sh_vertex_field_neighborhood()
{
  namespace file_ns = nodes::node_shader_frame_buffer_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(
      &ntype, "ShaderNodeVertexFieldNeighborhood"_ustr, SH_NODE_VERTEX_FIELD_NEIGHBORHOOD);
  ntype.ui_name = "Vertex Field Neighborhood";
  ntype.ui_description =
      "Summarize float values at edge-connected neighbors of the current vertex";
  ntype.enum_name_legacy = "VERTEX_FIELD_NEIGHBORHOOD";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = file_ns::vertex_field_neighborhood_declare;
  ntype.gpu_fn = file_ns::vertex_field_neighborhood_gpu;
  file_ns::init_buffer_storage_type(ntype);
  bke::node_register_type(ntype);
}

}  // namespace blender
