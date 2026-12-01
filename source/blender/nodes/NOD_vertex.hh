/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "GPU_material.hh"

namespace blender {
namespace bke {
struct bNodeType;
}

void register_node_tree_type_vertex();
void register_vertex_nodes();
bool vertex_node_type_supported(const bke::bNodeType &type);

/** Inline and lower into the caller's material; keep localtree alive through pass generation. */
Vector<GPUMaterialFromNodeTreeResult::Error> ntreeGPUVertexNodes(const bNodeTree &tree,
                                                                 bNodeTree &localtree,
                                                                 GPUMaterial *mat);

}  // namespace blender
