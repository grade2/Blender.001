/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

namespace blender {
namespace bke {
struct bNodeType;
}

void register_node_tree_type_compute();
void register_node_type_compute_group();
void register_compute_nodes();
void register_compute_value_nodes();
void register_compute_matrix_nodes();
bool compute_node_type_supported(const bke::bNodeType &type);

}  // namespace blender
