/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <bit>

#include "node_shader_util.hh"
#include "node_util.hh"

#include "DNA_object_types.h"

#include "BKE_modifier.hh"
#include "DEG_depsgraph_query.hh"
#include "ED_node.hh"
#include "RNA_access.hh"
#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {
namespace nodes::node_shader_bone_info_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Head"_ustr)
      .description("Evaluated bone head, also the translation column of the pose matrix");
  b.add_output<decl::Vector>("Tail"_ustr)
      .description("Evaluated bone tail");
  b.add_output<decl::Vector>("X Axis"_ustr)
      .description("Unit X direction of the pose");
  b.add_output<decl::Vector>("Y Axis"_ustr)
      .description("Unit Y direction along the bone");
  b.add_output<decl::Vector>("Z Axis"_ustr)
      .description("Unit Z direction of the pose");
  b.add_output<decl::Vector>("Rotation"_ustr)
      .description("XYZ Euler angles in radians");
  b.add_output<decl::Vector>("Scale"_ustr)
      .description("Lengths of the pose basis vectors");
  b.add_output<decl::Float>("Exists"_ustr)
      .description("One if the requested bone is available, otherwise zero");
  b.add_output<decl::Vector>("Pose X"_ustr)
      .description("First pose matrix column including scale");
  b.add_output<decl::Vector>("Pose Y"_ustr)
      .description("Second pose matrix column including scale");
  b.add_output<decl::Vector>("Pose Z"_ustr)
      .description("Third pose matrix column including scale");
  b.add_output<decl::Vector>("Rest X"_ustr)
      .description("First rest matrix column");
  b.add_output<decl::Vector>("Rest Y"_ustr)
      .description("Second rest matrix column");
  b.add_output<decl::Vector>("Rest Z"_ustr)
      .description("Third rest matrix column");
  b.add_output<decl::Vector>("Rest Head"_ustr)
      .description("Translation column of the rest matrix");
}

static void node_draw(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  layout.prop(ptr, "space", UI_ITEM_NONE, "", ICON_NONE);
  layout.prop(ptr, "armature", UI_ITEM_NONE, "", ICON_ARMATURE_DATA);
  Object *rig = RNA_pointer_get(ptr, "armature").data_as<Object>();
  if (!rig) {
    if (Object *object = ed::space_node::get_space_editor_object(C)) {
      rig = BKE_object_shader_armature(object);
    }
  }
  if (rig && rig->type == OB_ARMATURE && rig->data) {
    PointerRNA data_ptr = RNA_id_pointer_create(rig->data);
    layout.prop_search(ptr, "bone_name", &data_ptr, "bones", "", ICON_BONE_DATA);
  }
  else {
    layout.prop(ptr, "bone_name", UI_ITEM_NONE, "", ICON_BONE_DATA);
  }
}

static int node_gpu(GPUMaterial *mat,
                    bNode *node,
                    bNodeExecData * /*execdata*/,
                    GPUNodeStack * /*in*/,
                    GPUNodeStack *out)
{
  const auto &storage = *static_cast<const NodeShaderAttribute *>(node->storage);
  const uint32_t uid = node->id ? DEG_get_original_id(node->id)->session_uid : 0;
  GPU_material_flag_set(mat, GPU_MATFLAG_OBJECT_INFO);
  for (const int i : IndexRange(node->outputs.count())) {
    if (!out[i].hasoutput) {
      continue;
    }
    const GPUBoneOutput output = GPUBoneOutput(i + 1);
    uint32_t hash;
    GPUNodeLink *attr = GPU_uniform_attribute(
        mat, storage.name, false, &hash, {uid, uint8_t(node->custom1), output});
    const float hash_bits = std::bit_cast<float>(hash);
    GPUNodeGraph &graph = GPU_material_node_graph(*mat);
    GPUNodeLink *value, *vector, *alpha;
    if (!GPU_node_graph_link(graph,
                             "node_attribute_uniform",
                             {attr, GPU_constant(hash_bits), GPU_kernel_globals(), GPU_shading_data()},
                             {&value}) ||
        !GPU_node_graph_link(graph, "node_attribute", {value}, {nullptr, &vector, nullptr, &alpha}))
    {
      return false;
    }
    out[i].link = output == GPUBoneOutput::EXISTS ? alpha : vector;
  }
  return true;
}

}  // namespace nodes::node_shader_bone_info_cc

void register_node_type_sh_bone_info()
{
  namespace file_ns = nodes::node_shader_bone_info_cc;
  static bke::bNodeType ntype;
  sh_node_type_base(&ntype, "ShaderNodeBoneInfo"_ustr);
  ntype.ui_name = "Bone Info";
  ntype.ui_description = "Read the evaluated pose of a bone in EEVEE";
  ntype.enum_name_legacy = "BONE_INFO";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.add_ui_poll = object_eevee_shader_nodes_poll;
  ntype.declare = file_ns::node_declare;
  ntype.draw_buttons = file_ns::node_draw;
  ntype.initfunc = [](bNodeTree *, bNode *node) {
    node->storage = MEM_new<NodeShaderAttribute>("Bone Info");
  };
  bke::node_type_storage(ntype,
                         "NodeShaderAttribute",
                         node_free_standard_storage<NodeShaderAttribute>,
                         node_copy_standard_storage<NodeShaderAttribute>);
  ntype.gpu_fn = file_ns::node_gpu;
  bke::node_register_type(ntype);
}

}  // namespace blender
