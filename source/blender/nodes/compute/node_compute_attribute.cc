/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "node_compute_attribute.hh"

#include "BKE_node_runtime.hh"
#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"

namespace blender::nodes::compute {

bool instance_attribute_type_valid(const int type)
{
  return type >= int(InstanceAttributeType::Float) && type <= int(InstanceAttributeType::Color);
}

eNodeSocketDatatype instance_attribute_socket_type(const InstanceAttributeType type)
{
  switch (type) {
    case InstanceAttributeType::Float:
      return SOCK_FLOAT;
    case InstanceAttributeType::Int:
      return SOCK_INT;
    case InstanceAttributeType::Boolean:
      return SOCK_BOOLEAN;
    case InstanceAttributeType::Vector:
      return SOCK_VECTOR;
    case InstanceAttributeType::Color:
      return SOCK_RGBA;
  }
  return SOCK_FLOAT;
}

static eNodeSocketDatatype attribute_socket_type(NodeDeclarationBuilder &builder)
{
  const bNode *node = builder.node_or_null();
  if (node == nullptr || !instance_attribute_type_valid(node->custom1)) {
    return SOCK_FLOAT;
  }
  return instance_attribute_socket_type(InstanceAttributeType(node->custom1));
}

void declare_set_instance_attribute(NodeDeclarationBuilder &builder)
{
  builder.add_input<decl::Custom>("Instances"_ustr)
      .idname("NodeSocketComputeInstances")
      .hide_value();
  builder.add_input<decl::String>("Name"_ustr)
      .is_attribute_name()
      .description(
          "Static instance attribute name; different names occupy independent GPU fields");
  builder.add_input(attribute_socket_type(builder), "Value"_ustr);
  builder.add_output<decl::Custom>("Instances"_ustr).idname("NodeSocketComputeInstances");
}

void declare_named_instance_attribute(NodeDeclarationBuilder &builder)
{
  builder.add_input<decl::String>("Name"_ustr)
      .is_attribute_name()
      .description("Static name of the field on the current compute instance");
  builder.add_output(attribute_socket_type(builder), "Value"_ustr);
  builder.add_output<decl::Bool>("Exists"_ustr)
      .description("True only when this attribute has been written on the current instance");
}

std::optional<std::string> instance_attribute_name(const bNode &node, std::string &error)
{
  const bNodeSocket *socket = node.input_by_identifier("Name"_ustr);
  if (socket == nullptr || socket->type != SOCK_STRING || socket->default_value == nullptr) {
    error = "Named instance attribute requires a String Name input";
    return std::nullopt;
  }
  if (socket->is_directly_linked()) {
    error = "Instance attribute names must be static; dynamic Name links are unsupported";
    return std::nullopt;
  }
  const auto &value = *socket->default_value_typed<bNodeSocketValueString>();
  if (value.value == nullptr || value.value[0] == '\0') {
    error = "Instance attribute Name must not be empty";
    return std::nullopt;
  }
  std::string name(value.value);
  if (name.find_first_not_of(" \t\r\n") == std::string::npos) {
    error = "Instance attribute Name must contain a non-whitespace character";
    return std::nullopt;
  }
  return name;
}

}  // namespace blender::nodes::compute
