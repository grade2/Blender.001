/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_node.hh"
#include "DNA_node_types.h"
#include "NOD_compute.hh"
#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"
#include "RNA_access.hh"
#include "UI_interface_layout.hh"
#include "UI_resources.hh"

namespace blender {
namespace nodes::compute::values {

static bool poll(const bke::bNodeType *, const bNodeTree *tree, const char **hint)
{
  if (tree->type == NTREE_COMPUTE)
    return true;
  *hint = "Requires a compute node tree";
  return false;
}
static void compare_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Float>("A"_ustr);
  b.add_input<decl::Float>("B"_ustr);
  b.add_output<decl::Bool>("Result"_ustr);
}
static void compare_buttons(ui::Layout &layout, bContext *, PointerRNA *ptr)
{
  layout.prop(ptr, "operation", ui::ITEM_R_SPLIT_EMPTY_NAME, "", ICON_NONE);
}
static void switch_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Bool>("Switch"_ustr);
  b.add_input<decl::Float>("False"_ustr);
  b.add_input<decl::Float>("True"_ustr).default_value(1.0f);
  b.add_output<decl::Float>("Value"_ustr);
}
static void time_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Float>("Seconds"_ustr);
  b.add_output<decl::Float>("Frame"_ustr);
}
static void camera_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Position"_ustr);
  b.add_output<decl::Vector>("Direction"_ustr);
  b.add_output<decl::Vector>("Viewport Size"_ustr);
}
static void random_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Int>("ID"_ustr).min(0).max(16777215);
  b.add_input<decl::Int>("Seed"_ustr).min(0).max(16777215);
  b.add_input<decl::Float>("Min"_ustr);
  b.add_input<decl::Float>("Max"_ustr).default_value(1.0f);
  b.add_output<decl::Float>("Value"_ustr);
}
}  // namespace nodes::compute::values

void register_compute_value_nodes()
{
  using namespace nodes::compute::values;
  struct Definition {
    const char *id;
    const char *name;
    void (*declare)(nodes::NodeDeclarationBuilder &);
  };
  static const Definition definitions[] = {
      {"ComputeNodeCompare", "Compare", compare_declare},
      {"ComputeNodeSwitch", "Switch", switch_declare},
      {"ComputeNodeRandom", "Random Value", random_declare},
      {"ComputeNodeTime", "Scene Time", time_declare},
      {"ComputeNodeCamera", "Camera", camera_declare},
  };
  static bke::bNodeType types[ARRAY_SIZE(definitions)];
  for (int i = 0; i < ARRAY_SIZE(definitions); i++) {
    auto &type = types[i];
    const auto &def = definitions[i];
    bke::node_type_base_custom(type, def.id, def.name, "", NODE_CLASS_CONVERTER);
    type.poll = poll;
    type.declare = def.declare;
    type.draw_buttons = i == 0 ? compare_buttons : nullptr;
    type.rna_ext.srna = RNA_struct_find(def.id);
    BLI_assert(type.rna_ext.srna);
    RNA_struct_blender_type_set(type.rna_ext.srna, &type);
    bke::node_register_type(type);
  }
}
}  // namespace blender
