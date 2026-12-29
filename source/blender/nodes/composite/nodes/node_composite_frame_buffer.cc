/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_compute_contexts.hh"
#include "BKE_main.hh"
#include "BKE_type_conversions.hh"

#include "BLI_unique_hash.hh"

#include "DEG_depsgraph_query.hh"

#include "DNA_scene_types.h"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "COM_conversion_operation.hh"
#include "COM_frame_buffer_store.hh"
#include "COM_node_operation.hh"

#include "node_composite_util.hh"

namespace blender::nodes::node_composite_frame_buffer_cc {

NODE_STORAGE_FUNCS(NodeCompositorFrameBuffer)

static eNodeSocketDatatype socket_type(NodeDeclarationBuilder &b)
{
  const bNode *node = b.node_or_null();
  return node ? node_storage(*node).data_type : SOCK_RGBA;
}

static StructureType structure_type(const eNodeSocketDatatype type)
{
  return type == SOCK_MATRIX ? StructureType::Single : StructureType::Dynamic;
}

static void set_node_declare(NodeDeclarationBuilder &b)
{
  const eNodeSocketDatatype type = socket_type(b);
  b.add_input(type, "Value"_ustr)
      .compositor_realization_mode(CompositorInputRealizationMode::None)
      .structure_type(structure_type(type));
  b.add_output(type, "Value"_ustr).structure_type(structure_type(type));
}

static void read_node_declare(NodeDeclarationBuilder &b)
{
  const eNodeSocketDatatype type = socket_type(b);
  b.add_output(type, "Value"_ustr).structure_type(structure_type(type));
}

static void node_init(bNodeTree * /*tree*/, bNode *node)
{
  node->storage = MEM_new<NodeCompositorFrameBuffer>(__func__);
}

static void node_draw_buttons(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "buffer_name", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  layout.prop(ptr, "data_type", UI_ITEM_NONE, "", ICON_NONE);
}

using namespace blender::compositor;

static void append_scope_string(UniqueHashBytes &bytes, const StringRef text)
{
  bytes.add(uint64_t(text.size()));
  if (!text.is_empty()) {
    bytes.data.extend(reinterpret_cast<const std::byte *>(text.data()), text.size());
  }
}

static void append_scope_id(UniqueHashBytes &bytes, const ID &id)
{
  const char *library_path = id.lib ? BKE_main_blendfile_path_from_library(*id.lib) : "";
  append_scope_string(bytes, id.name);
  append_scope_string(bytes, library_path);
}

static FrameBufferScope frame_buffer_scope(const ComputeContext &context,
                                           const Scene &scene,
                                           const bNodeTree &tree)
{
  UniqueHashBytes runtime;
  runtime.add(context.hash());
  UniqueHashBytes durable;
  durable.add(uint32_t(context.parents_num()));
  auto append_tree = [&](const bNodeTree &node_tree) {
    const ID &id = *DEG_get_original_id(&node_tree.id);
    runtime.add(id.session_uid);
    append_scope_id(durable, id);
  };

  /* The compute hash identifies group instances but not the trees assigned to them. */
  append_tree(tree);
  const ComputeContext *ancestor = &context;
  while (const auto *group = dynamic_cast<const bke::GroupNodeComputeContext *>(ancestor)) {
    append_tree(*group->tree());
    durable.add(group->node_id());
    ancestor = group->parent();
  }

  /* Only scene compositor effects have a frame buffer store. */
  const auto &effect = dynamic_cast<const bke::SceneCompositorEffectComputeContext &>(*ancestor);
  append_scope_string(durable, effect.effect().name);
  append_scope_id(durable, *DEG_get_original_id(&scene.id));

  return {ComputeContextHash::from_bytes(runtime.data.data(), runtime.data.size()).hash(),
          ComputeContextHash::from_bytes(durable.data.data(), durable.data.size()).hash()};
}

class SetFrameBufferOperation : public NodeOperation {
 public:
  using NodeOperation::NodeOperation;

  void execute() override
  {
    const Result &input = this->get_input("Value"_ustr);
    if (this->is_result_needed("Value"_ustr)) {
      Result &output = this->get_result("Value"_ustr);
      output.set_precision(input.precision());
      output.share_data(input);
    }

    FrameBufferStore *store = this->context().frame_buffer_store();
    const StringRef name = node_storage(this->node()).buffer_name;
    if (!store || name.is_empty()) {
      return;
    }

    const FrameBufferScope scope = frame_buffer_scope(
        this->get_compute_context(), this->context().get_scene(), this->node().owner_tree());
    const FrameBufferWriteStatus status = store->write(
        this->context().get_view_name(), scope, name, input);
    switch (status) {
      case FrameBufferWriteStatus::Stored:
        break;
      case FrameBufferWriteStatus::Duplicate:
        this->add_warning(NodeWarningType::Warning, "Multiple nodes write to this frame buffer");
        break;
      case FrameBufferWriteStatus::Invalid:
        this->add_warning(NodeWarningType::Warning, "Could not write to the frame buffer");
        break;
    }
  }
};

class ReadFrameBufferOperation : public NodeOperation {
 public:
  using NodeOperation::NodeOperation;

  void execute() override
  {
    if (!this->is_result_needed("Value"_ustr)) {
      return;
    }
    Result &output = this->get_result("Value"_ustr);

    const FrameBufferStore *store = this->context().frame_buffer_store();
    const StringRef name = node_storage(this->node()).buffer_name;
    Result stored = this->context().create_result(output.type());
    if (!store || name.is_empty() ||
        !store->read(this->context().get_view_name(),
                     frame_buffer_scope(this->get_compute_context(),
                                        this->context().get_scene(),
                                        this->node().owner_tree()),
                     name,
                     stored))
    {
      output.allocate_invalid();
      return;
    }

    if (stored.type() == output.type()) {
      output.set_precision(stored.precision());
      output.share_data(stored);
    }
    else if (stored.type() != ResultType::Float4x4 && output.type() != ResultType::Float4x4 &&
             bke::get_implicit_type_conversions().is_convertible(stored.get_cpp_type(),
                                                                 output.get_cpp_type()))
    {
      ConversionOperation conversion(this->context(), stored.type(), output.type());
      conversion.map_input_to_result(&stored);
      conversion.execute();
      Result &converted = conversion.get_result();
      output.share_data(converted);
      converted.reset();
    }
    else {
      output.allocate_invalid();
      this->add_warning(NodeWarningType::Warning,
                        "Frame buffer data cannot be converted to this type");
    }
    stored.reset();
  }
};

static NodeOperation *get_set_operation(Context &context, const bNode &node)
{
  return new SetFrameBufferOperation(context, node);
}

static NodeOperation *get_read_operation(Context &context, const bNode &node)
{
  return new ReadFrameBufferOperation(context, node);
}

static void node_register_common(bke::bNodeType &ntype)
{
  ntype.initfunc = node_init;
  ntype.draw_buttons = node_draw_buttons;
  bke::node_type_storage(ntype,
                         "NodeCompositorFrameBuffer",
                         node_free_standard_storage<NodeCompositorFrameBuffer>,
                         node_copy_standard_storage<NodeCompositorFrameBuffer>);
  bke::node_register_type(ntype);
}

static void set_node_register()
{
  static bke::bNodeType ntype;
  cmp_node_type_base(&ntype, "CompositorNodeSetFrameBuffer"_ustr);
  ntype.ui_name = "Set Frame Buffer";
  ntype.ui_description = "Store the input for the next frame and pass it through unchanged";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = set_node_declare;
  ntype.get_compositor_operation = get_set_operation;
  node_register_common(ntype);
}
NOD_REGISTER_NODE(set_node_register)

static void read_node_register()
{
  static bke::bNodeType ntype;
  cmp_node_type_base(&ntype, "CompositorNodeReadFrameBuffer"_ustr);
  ntype.ui_name = "Read Frame Buffer";
  ntype.ui_description = "Read the value stored in a named buffer on the previous frame";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = read_node_declare;
  ntype.get_compositor_operation = get_read_operation;
  node_register_common(ntype);
}
NOD_REGISTER_NODE(read_node_register)

}  // namespace blender::nodes::node_composite_frame_buffer_cc
