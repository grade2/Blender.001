/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include "MEM_guardedalloc.h"

#include "DNA_material_types.h"
#include "DNA_node_types.h"
#include "DNA_object_types.h"

#include "BLI_utildefines.hh"

#include "BKE_context.hh"
#include "BKE_layer.hh"
#include "BKE_material.hh"
#include "BKE_node.hh"

#include "BLT_translation.hh"

#include "RNA_prototypes.hh"

#include "UI_resources.hh"

#include "NOD_vertex.hh"

#include "node_common.h"

namespace blender {

static void vertex_get_from_context(const bContext *C,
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
  if (object == nullptr || object->type != OB_MESH) {
    return;
  }

  *r_from = &object->id;
  Material *material = BKE_object_material_get(object, object->actcol);
  if (material != nullptr) {
    *r_id = &material->id;
    *r_ntree = material->vertex_node_tree;
  }
}

static void vertex_update(bNodeTree *tree)
{
  bke::node_tree_set_output(*tree);
  ntree_update_reroute_nodes(tree);
}

static bool vertex_socket_type_supported(const eNodeSocketDatatype type)
{
  return ELEM(type, SOCK_FLOAT, SOCK_INT, SOCK_BOOLEAN, SOCK_VECTOR, SOCK_RGBA);
}

static bool vertex_valid_socket_type(bke::bNodeTreeType * /*treetype*/,
                                     bke::bNodeSocketType *socket_type)
{
  return bke::node_is_static_socket_type(*socket_type) &&
         vertex_socket_type_supported(socket_type->type);
}

static bool vertex_validate_link(const eNodeSocketDatatype from, const eNodeSocketDatatype to)
{
  return vertex_socket_type_supported(from) && vertex_socket_type_supported(to);
}

void register_node_tree_type_vertex()
{
  bke::bNodeTreeType *type = MEM_new<bke::bNodeTreeType>(__func__);
  type->type = NTREE_VERTEX;
  type->idname = "VertexNodeTree"_ustr;
  type->group_idname = "VertexNodeGroup"_ustr;
  type->ui_name = N_("Vertex Nodes");
  type->ui_icon = ICON_NODETREE;
  type->ui_description = N_("Edit GPU vertex deformation using nodes");
  type->update = vertex_update;
  type->get_from_context = vertex_get_from_context;
  type->valid_socket_type = vertex_valid_socket_type;
  type->validate_link = vertex_validate_link;
  type->rna_ext.srna = RNA_VertexNodeTree;
  bke::node_tree_type_add(*type);
}

}  // namespace blender
