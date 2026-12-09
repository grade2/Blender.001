/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup shdnodes
 */

#include "BLI_array.hh"

#include "BKE_node_runtime.hh"
#include "BKE_node_tree_zones.hh"

#include "BLT_translation.hh"
#include "BLO_read_write.hh"

#include "NOD_shader_vertex_calculation.hh"
#include "NOD_socket_items_blend.hh"
#include "NOD_socket_items_ops.hh"
#include "NOD_socket_items_ui.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"
#include "UI_interface_layout.hh"

#include "node_shader_util.hh"

namespace blender::nodes {

StructRNA **VertexCalculationItemsAccessor::item_srna = &RNA_NodeShaderVertexCalculationItem;

void VertexCalculationItemsAccessor::blend_write_item(BlendWriter *writer, const ItemT &item)
{
  writer->write_string(item.name);
}

void VertexCalculationItemsAccessor::blend_read_data_item(BlendDataReader *reader, ItemT &item)
{
  BLO_read_string(reader, &item.name);
}

namespace node_shader_vertex_calculation_cc {

static const bNode *find_output(const bNodeTree &tree, const bNode &input)
{
  const bke::bNodeZoneType &type = *bke::zone_type_by_node_type(input.type_legacy);
  return type.get_corresponding_output(tree, input);
}

template<bool is_input> static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();
  const bNodeTree *tree = b.tree_or_null();
  const bNode *node = b.node_or_null();
  if (node && tree) {
    const bNode *output = is_input ? find_output(*tree, *node) : node;
    if (output) {
      const auto &storage = *static_cast<const NodeShaderVertexCalculationOutput *>(output->storage);
      for (const NodeShaderVertexCalculationItem &item : Span(storage.items, storage.items_num)) {
        const UString name = item.name ? UString(item.name) : ""_ustr;
        const UString identifier(VertexCalculationItemsAccessor::socket_identifier_for_item(item));
        b.add_input(item.socket_type, name, identifier)
            .socket_name_ptr(&tree->id, *VertexCalculationItemsAccessor::item_srna, &item, "name");
        b.add_output(item.socket_type, name, identifier).align_with_previous();
      }
    }
  }
  b.add_input<decl::Extend>(""_ustr, "__extend__"_ustr)
      .custom_draw(socket_items::ui::draw_extend_socket_fn<VertexCalculationItemsAccessor>());
  b.add_output<decl::Extend>(""_ustr, "__extend__"_ustr).align_with_previous();
}

static void input_init(bNodeTree * /*tree*/, bNode *node)
{
  node->storage = MEM_new<NodeShaderVertexCalculationInput>(__func__);
}

static void output_init(bNodeTree *tree, bNode *node)
{
  node->storage = MEM_new<NodeShaderVertexCalculationOutput>(__func__);
  socket_items::add_item_with_socket_type_and_name<VertexCalculationItemsAccessor>(
      *tree, *node, SOCK_FLOAT, DATA_("Value"));
}

static void output_free(bNode *node)
{
  socket_items::destruct_array<VertexCalculationItemsAccessor>(*node);
  MEM_delete(static_cast<NodeShaderVertexCalculationOutput *>(node->storage));
}

static void output_copy(bNodeTree * /*tree*/, bNode *dst, const bNode *src)
{
  const auto &storage = *static_cast<const NodeShaderVertexCalculationOutput *>(src->storage);
  dst->storage = MEM_new<NodeShaderVertexCalculationOutput>(__func__, dna::shallow_copy(storage));
  socket_items::copy_array<VertexCalculationItemsAccessor>(*src, *dst);
}

template<bool is_input> static bool node_insert_link(bke::NodeInsertLinkParams &params)
{
  bNode *output = is_input ? const_cast<bNode *>(find_output(params.ntree, params.node)) :
                            &params.node;
  return output && socket_items::try_add_item_via_any_extend_socket<VertexCalculationItemsAccessor>(
                       params.ntree, params.node, *output, params.link);
}

static void output_blend_write(const bNodeTree & /*tree*/, const bNode &node, BlendWriter &writer)
{
  socket_items::blend_write<VertexCalculationItemsAccessor>(&writer, node);
}

static void output_blend_read(bNodeTree & /*tree*/, bNode &node, BlendDataReader &reader)
{
  socket_items::blend_read_data<VertexCalculationItemsAccessor>(&reader, node);
}

static void node_operators()
{
  socket_items::ops::make_common_operators<VertexCalculationItemsAccessor>();
}

static void node_layout_ex(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  bNodeTree &tree = *reinterpret_cast<bNodeTree *>(ptr->owner_id);
  bNode &node = *ptr->data_as<bNode>();
  bNode *output = node.type_legacy == SH_NODE_VERTEX_CALCULATION_INPUT ?
                      const_cast<bNode *>(find_output(tree, node)) : &node;
  if (!output) {
    return;
  }
  if (ui::Layout *panel = layout.panel(C, "zone_items", false, IFACE_("Vertex Calculation Items"))) {
    socket_items::ui::draw_items_list_with_operators<VertexCalculationItemsAccessor>(
        C, panel, tree, *output);
    socket_items::ui::draw_active_item_props<VertexCalculationItemsAccessor>(
        tree, *output, [&](PointerRNA *item_ptr) {
          panel->use_property_split_set(true);
          panel->use_property_decorate_set(false);
          panel->prop(item_ptr, "socket_type", UI_ITEM_NONE, std::nullopt, ICON_NONE);
        });
  }
}

template<bool is_input>
static int node_gpu(GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  int sockets_num = 0;
  while (!out[sockets_num].end) {
    sockets_num++;
  }
  Array<GPUNodeStack, 8> input(sockets_num + 1, GPUNodeStack{});
  for (const int i : IndexRange(sockets_num)) {
    if (!out[i].hasoutput) {
      continue;
    }
    const char *function;
    switch (out[i].type) {
      case GPU_FLOAT:
        function = is_input ? "node_vertex_zone_input_float" : "node_vertex_zone_output_float";
        break;
      case GPU_VEC3:
        function = is_input ? "node_vertex_zone_input_vector" : "node_vertex_zone_output_vector";
        break;
      case GPU_VEC4:
        function = is_input ? "node_vertex_zone_input_color" : "node_vertex_zone_output_color";
        break;
      default:
        continue;
    }
    /* Keep the socket index stable so the GPU stack resolves the correct default uniform. */
    input[i] = in[i];
    input[i + 1].end = true;
    if (!GPU_stack_link(mat, node, function, input.data(), nullptr, &out[i].link)) {
      return false;
    }
    input[i] = {};
    input[i + 1].end = false;
  }
  return true;
}

}  // namespace node_shader_vertex_calculation_cc
}  // namespace blender::nodes

namespace blender {

void register_node_type_sh_vertex_calculation()
{
  namespace file_ns = nodes::node_shader_vertex_calculation_cc;
  static bke::bNodeType input_type;
  sh_node_type_base(
      &input_type, "ShaderNodeVertexCalculationInput"_ustr, SH_NODE_VERTEX_CALCULATION_INPUT);
  input_type.ui_name = "Vertex Calculation Input";
  input_type.ui_description = "Pass values into the vertex calculation zone (EEVEE only)";
  input_type.enum_name_legacy = "VERTEX_CALCULATION_INPUT";
  input_type.nclass = NODE_CLASS_INTERFACE;
  input_type.declare = file_ns::node_declare<true>;
  input_type.initfunc = file_ns::input_init;
  input_type.insert_link = file_ns::node_insert_link<true>;
  input_type.draw_buttons_ex = file_ns::node_layout_ex;
  input_type.add_ui_poll = object_eevee_shader_nodes_poll;
  input_type.gather_link_search_ops = nullptr;
  input_type.no_muting = true;
  input_type.gpu_fn = file_ns::node_gpu<true>;
  bke::node_type_storage(input_type,
                         "NodeShaderVertexCalculationInput",
                         node_free_standard_storage<NodeShaderVertexCalculationInput>,
                         node_copy_standard_storage<NodeShaderVertexCalculationInput>);
  bke::node_register_type(input_type);

  static bke::bNodeType output_type;
  sh_node_type_base(
      &output_type, "ShaderNodeVertexCalculationOutput"_ustr, SH_NODE_VERTEX_CALCULATION_OUTPUT);
  output_type.ui_name = "Vertex Calculation Output";
  output_type.ui_description = "Interpolate vertex calculation results across the surface (EEVEE only)";
  output_type.enum_name_legacy = "VERTEX_CALCULATION_OUTPUT";
  output_type.nclass = NODE_CLASS_INTERFACE;
  output_type.declare = file_ns::node_declare<false>;
  output_type.initfunc = file_ns::output_init;
  output_type.insert_link = file_ns::node_insert_link<false>;
  output_type.draw_buttons_ex = file_ns::node_layout_ex;
  output_type.register_operators = file_ns::node_operators;
  output_type.blend_write_storage_content = file_ns::output_blend_write;
  output_type.blend_data_read_storage_content = file_ns::output_blend_read;
  output_type.add_ui_poll = object_eevee_shader_nodes_poll;
  output_type.gather_link_search_ops = nullptr;
  output_type.no_muting = true;
  output_type.gpu_fn = file_ns::node_gpu<false>;
  bke::node_type_storage(output_type, "NodeShaderVertexCalculationOutput", file_ns::output_free,
                         file_ns::output_copy);
  bke::node_register_type(output_type);
}

}  // namespace blender
