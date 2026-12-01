/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include "MEM_guardedalloc.h"

#include "DNA_node_types.h"
#include "DNA_object_types.h"

#include "BLI_listbase.hh"
#include "BLI_math_vector_c.hh"
#include "BLI_string.hh"
#include "BLI_utildefines.hh"

#include "BKE_context.hh"
#include "BKE_layer.hh"
#include "BKE_node.hh"

#include "BLT_translation.hh"

#include "RNA_access.hh"
#include "RNA_prototypes.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "NOD_common.hh"
#include "NOD_compute.hh"

#include "node_common.h"
#include "node_util.hh"

namespace blender {

static bool compute_poll(const bke::bNodeType * /*type*/,
                         const bNodeTree *tree,
                         const char **r_disabled_hint)
{
  if (tree->type != NTREE_COMPUTE) {
    *r_disabled_hint = RPT_("Not a compute node tree");
    return false;
  }
  return true;
}

static void compute_get_from_context(const bContext *C,
                                     bke::bNodeTreeType * /*treetype*/,
                                     bNodeTree **r_ntree,
                                     ID **r_id,
                                     ID **r_from)
{
  const Main *bmain = CTX_data_main(C);
  const Scene *scene = CTX_data_scene(C);
  ViewLayer *view_layer = CTX_data_view_layer(C);
  BKE_view_layer_synced_ensure(*bmain, scene, view_layer);
  Object *object = BKE_view_layer_active_object_get(view_layer);
  if (object && object->type == OB_MESH) {
    *r_from = &object->id;
    *r_id = &object->id;
    *r_ntree = object->compute_node_tree;
  }
}

static void compute_update(bNodeTree *tree)
{
  /* Group Output follows Blender's active-output convention; Compute Outputs are all roots. */
  bke::node_tree_set_output(*tree);
  for (bNode &node : tree->nodes) {
    if (STREQ(node.idname, "ComputeNodeOutput")) {
      node.flag |= NODE_DO_OUTPUT;
    }
  }
  ntree_update_reroute_nodes(tree);
}

static bool compute_value_socket_supported(const eNodeSocketDatatype type)
{
  return ELEM(
      type, SOCK_FLOAT, SOCK_INT, SOCK_BOOLEAN, SOCK_VECTOR, SOCK_RGBA, SOCK_MATRIX, SOCK_OBJECT);
}

static bool compute_valid_socket_type(bke::bNodeTreeType * /*type*/,
                                      bke::bNodeSocketType *socket_type)
{
  if (socket_type->type == SOCK_CUSTOM) {
    return ELEM(socket_type->idname,
                "NodeSocketComputeInstances"_ustr,
                "NodeSocketComputeBuffer"_ustr,
                "NodeSocketComputeGeometry"_ustr);
  }
  return bke::node_is_static_socket_type(*socket_type) &&
         compute_value_socket_supported(socket_type->type);
}

static bool compute_validate_link(const eNodeSocketDatatype from, const eNodeSocketDatatype to)
{
  /* The compiler validates the exact resource idname; the legacy callback has only enums. */
  if (from == SOCK_CUSTOM || to == SOCK_CUSTOM) {
    return from == to;
  }
  if (ELEM(from, SOCK_OBJECT, SOCK_MATRIX) || ELEM(to, SOCK_OBJECT, SOCK_MATRIX)) {
    return from == to;
  }
  return compute_value_socket_supported(from) && compute_value_socket_supported(to);
}

static void register_resource_socket(const char *idname,
                                     const char *interface_idname,
                                     const char *label)
{
  auto *type = MEM_new<bke::bNodeSocketType>(__func__);
  type->free_self = [](bke::bNodeSocketType *type) { MEM_delete(type); };
  type->idname = UString(idname);
  type->label = label;
  type->type = SOCK_CUSTOM;
  type->ext_socket.srna = RNA_struct_find(idname);
  type->ext_interface.srna = RNA_struct_find(interface_idname);
  BLI_assert(type->ext_socket.srna && type->ext_interface.srna);
  RNA_struct_blender_type_set(type->ext_socket.srna, type);
  RNA_struct_blender_type_set(type->ext_interface.srna, type);
  type->draw = [](bContext *, ui::Layout *layout, PointerRNA *, PointerRNA *, StringRef text) {
    layout->label(text, ICON_NONE);
  };
  type->draw_color_simple = [](const bke::bNodeSocketType *socket, float *color) {
    if (socket->idname == "NodeSocketComputeInstances"_ustr) {
      copy_v4_fl4(color, 0.20f, 0.65f, 0.42f, 1.0f);
    }
    else if (socket->idname == "NodeSocketComputeBuffer"_ustr) {
      copy_v4_fl4(color, 0.45f, 0.55f, 0.85f, 1.0f);
    }
    else {
      copy_v4_fl4(color, 0.65f, 0.45f, 0.20f, 1.0f);
    }
  };
  type->use_link_limits_of_type = true;
  type->input_link_limit = 1;
  type->output_link_limit = 0xFFF;
  bke::node_register_socket_type(*type);
}

void register_node_tree_type_compute()
{
  register_resource_socket(
      "NodeSocketComputeInstances", "NodeTreeInterfaceSocketComputeInstances", "Instances");
  register_resource_socket(
      "NodeSocketComputeBuffer", "NodeTreeInterfaceSocketComputeBuffer", "Buffer");
  register_resource_socket(
      "NodeSocketComputeGeometry", "NodeTreeInterfaceSocketComputeGeometry", "Geometry Source");

  auto *type = MEM_new<bke::bNodeTreeType>(__func__);
  type->type = NTREE_COMPUTE;
  type->idname = "ComputeNodeTree"_ustr;
  type->group_idname = "ComputeNodeGroup"_ustr;
  type->ui_name = N_("Compute Nodes");
  type->ui_icon = ICON_NODETREE;
  type->ui_description = N_("Edit GPU object instances and buffer computation using nodes");
  type->update = compute_update;
  type->get_from_context = compute_get_from_context;
  type->valid_socket_type = compute_valid_socket_type;
  type->validate_link = compute_validate_link;
  type->rna_ext.srna = RNA_ComputeNodeTree;
  bke::node_tree_type_add(*type);
}

void register_node_type_compute_group()
{
  static bke::bNodeType group;
  bke::node_type_base_custom(group, "ComputeNodeGroup", "Group", "GROUP", NODE_CLASS_GROUP);
  group.type_legacy = NODE_GROUP;
  group.poll = compute_poll;
  group.poll_instance = node_group_poll_instance;
  group.insert_link = node_insert_link_default;
  group.ui_class = node_group_ui_class;
  group.ui_description_fn = node_group_ui_description;
  group.labelfunc = node_group_label;
  group.declare = nodes::node_group_declare;
  group.rna_ext.srna = RNA_struct_find("ComputeNodeGroup");
  BLI_assert(group.rna_ext.srna);
  RNA_struct_blender_type_set(group.rna_ext.srna, &group);
  bke::node_register_type(group);
}

}  // namespace blender
