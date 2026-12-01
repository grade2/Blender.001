/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <optional>
#include <string>

#include "DNA_node_types.h"

namespace blender {
namespace nodes {
class NodeDeclarationBuilder;
namespace compute {

/** Values stored in bNode.custom1; keep stable for blend-file compatibility. */
enum class InstanceAttributeType : int16_t {
  Float = 0,
  Int = 1,
  Boolean = 2,
  Vector = 3,
  Color = 4,
};

constexpr int instance_attribute_slot_capacity = 8;
eNodeSocketDatatype instance_attribute_socket_type(InstanceAttributeType type);
bool instance_attribute_type_valid(int type);
void declare_set_instance_attribute(NodeDeclarationBuilder &builder);
void declare_named_instance_attribute(NodeDeclarationBuilder &builder);
/** Names determine the static record layout. Dynamic string expressions are rejected. */
std::optional<std::string> instance_attribute_name(const bNode &node, std::string &error);

}  // namespace compute
}  // namespace nodes
}  // namespace blender
