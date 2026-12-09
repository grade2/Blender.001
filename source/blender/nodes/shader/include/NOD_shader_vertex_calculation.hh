/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "DNA_node_types.h"

#include "NOD_socket_items.hh"

namespace blender::nodes {

struct VertexCalculationItemsAccessor : public socket_items::SocketItemsAccessorDefaults {
  using ItemT = NodeShaderVertexCalculationItem;
  static StructRNA **item_srna;
  static constexpr StringRefNull node_idname = "ShaderNodeVertexCalculationOutput";
  static constexpr bool has_type = true;
  static constexpr bool has_name = true;
  struct operator_idnames {
    static constexpr StringRefNull add_item = "NODE_OT_vertex_calculation_item_add";
    static constexpr StringRefNull remove_item = "NODE_OT_vertex_calculation_item_remove";
    static constexpr StringRefNull move_item = "NODE_OT_vertex_calculation_item_move";
  };
  struct ui_idnames {
    static constexpr StringRefNull list = "NODE_UL_vertex_calculation_items";
  };
  struct rna_names {
    static constexpr StringRefNull items = "zone_items";
    static constexpr StringRefNull active_index = "active_index";
  };

  static socket_items::SocketItemsRef<ItemT> get_items_from_node(bNode &node)
  {
    auto &storage = *static_cast<NodeShaderVertexCalculationOutput *>(node.storage);
    return {&storage.items, &storage.items_num, &storage.active_index};
  }

  static void copy_item(const ItemT &src, ItemT &dst)
  {
    dst = src;
    dst.name = BLI_strdup_null(src.name);
  }

  static void destruct_item(ItemT *item)
  {
    MEM_SAFE_DELETE(item->name);
  }

  static void blend_write_item(BlendWriter *writer, const ItemT &item);
  static void blend_read_data_item(BlendDataReader *reader, ItemT &item);

  static eNodeSocketDatatype get_socket_type(const ItemT &item)
  {
    return item.socket_type;
  }

  static char **get_name(ItemT &item)
  {
    return &item.name;
  }

  static bool supports_socket_type(const eNodeSocketDatatype type, int /*tree_type*/)
  {
    return ELEM(type, SOCK_FLOAT, SOCK_VECTOR, SOCK_RGBA);
  }

  static void init_with_socket_type_and_name(bNode &node,
                                             ItemT &item,
                                             const eNodeSocketDatatype type,
                                             const char *name)
  {
    auto &storage = *static_cast<NodeShaderVertexCalculationOutput *>(node.storage);
    item.socket_type = type;
    item.identifier = storage.next_identifier++;
    socket_items::set_item_name_and_make_unique<VertexCalculationItemsAccessor>(node, item, name);
  }

  static std::string socket_identifier_for_item(const ItemT &item)
  {
    return "Item_" + std::to_string(item.identifier);
  }
};

}  // namespace blender::nodes
