/* SPDX-FileCopyrightText: 2026 Blender Authors
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "BKE_node.hh"
#include "NOD_compute.hh"
#include "NOD_node_declaration.hh"
#include "NOD_socket_declarations.hh"
#include "RNA_access.hh"

namespace blender {
namespace nodes::compute::matrices {
static bool poll(const bke::bNodeType *, const bNodeTree *tree, const char **hint)
{
  if (tree->type == NTREE_COMPUTE)
    return true;
  *hint = "Requires a compute node tree";
  return false;
}
static void compose_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Matrix>("Matrix"_ustr);
  for (int column = 0; column < 4; column++) {
    for (int row = 0; row < 4; row++) {
      const UString name(std::string("Column ") + std::to_string(column + 1) + " Row " +
                         std::to_string(row + 1));
      b.add_input<decl::Float>(name).default_value(column == row ? 1.0f : 0.0f);
    }
  }
}
static void transform_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Custom>("Instances"_ustr).idname("NodeSocketComputeInstances").hide_value();
  b.add_input<decl::Matrix>("Matrix"_ustr);
  b.add_output<decl::Custom>("Instances"_ustr).idname("NodeSocketComputeInstances");
}
}  // namespace nodes::compute::matrices
void register_compute_matrix_nodes()
{
  using namespace nodes::compute::matrices;
  static bke::bNodeType compose, transform;
  bke::node_type_base_custom(
      compose, "ComputeNodeComposeMatrix", "Compose Matrix", "", NODE_CLASS_CONVERTER);
  compose.poll = poll;
  compose.declare = compose_declare;
  compose.rna_ext.srna = RNA_struct_find("ComputeNodeComposeMatrix");
  BLI_assert(compose.rna_ext.srna);
  RNA_struct_blender_type_set(compose.rna_ext.srna, &compose);
  bke::node_register_type(compose);
  bke::node_type_base_custom(transform,
                             "ComputeNodeTransformInstancesMatrix",
                             "Transform Instances by Matrix",
                             "",
                             NODE_CLASS_OP_VECTOR);
  transform.poll = poll;
  transform.declare = transform_declare;
  transform.rna_ext.srna = RNA_struct_find("ComputeNodeTransformInstancesMatrix");
  BLI_assert(transform.rna_ext.srna);
  RNA_struct_blender_type_set(transform.rna_ext.srna, &transform);
  bke::node_register_type(transform);
}
}  // namespace blender
