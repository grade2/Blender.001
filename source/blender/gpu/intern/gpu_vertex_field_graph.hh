/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <algorithm>
#include <cstdio>
#include "BLI_utildefines.hh"
#include "BLI_string_ref.hh"

#include "gpu_node_graph.hh"
#include "GPU_vertex_field.hh"
#include "BLI_vector.hh"

namespace blender::vertex_field {

inline bool is_read(const GPUNode &node)
{
  return ELEM(StringRef(node.name), "node_material_buffer_read", "node_material_buffer_read_vector");
}

inline bool is_neighborhood(const GPUNode &node)
{
  return StringRef(node.name) == "node_material_buffer_neighborhood";
}

/* Slot -1 is reserved for invalid reads. Current slots start at -2. */
inline int read_slot(const GPUNode &node)
{
  const GPUInput *input = node.inputs.first();
  if (is_read(node)) {
    input = input->next;
  }
  else if (!is_neighborhood(node) && StringRef(node.name) != "node_material_buffer_statistics") {
    return -1;
  }
  return std::get<int>(input->constant_data);
}

inline int current_slot(const GPUNode &node)
{
  const int slot = read_slot(node);
  return slot <= -2 ? -(slot + 2) : -1;
}

inline Vector<GPUVertexFieldUsage> field_usage(GPUNodeGraph &graph, const int slots)
{
  Vector<GPUVertexFieldUsage> usage(slots, GPUVertexFieldUsage{});
  for (const GPUNode &node : graph.nodes) {
    const int slot = read_slot(node);
    if (slot == -1) {
      continue;
    }
    const bool stats = StringRef(node.name) == "node_material_buffer_statistics";
    if (slot >= 0) {
      usage[slot].previous_points |= !stats;
      usage[slot].previous_statistics |= stats;
    }
    else {
      GPUVertexFieldUsage &field = usage[-(slot + 2)];
      field.current_points |= !stats;
      field.current_statistics |= stats;
    }
  }
  return usage;
}

/** Only allocate interpolators for neighborhood results that reach the surface. */
inline int varying_count(const GPUNode &node)
{
  if (is_read(node)) {
    return 1;
  }
  return is_neighborhood(node) &&
                 (node.tag & (GPU_NODE_TAG_SURFACE | GPU_NODE_TAG_AOV | GPU_NODE_TAG_FUNCTION)) ?
             2 : 0;
}

/* Called after pruning and code generation, just before releasing the graph. Reuse the
 * native graph traversal (including implicit zone links) rather than traversing bNodes. */
inline Vector<int> evaluation_levels(GPUNodeGraph &graph, Span<const GPUFrameBufferState> states)
{
  Vector<GPUNode *> reads;
  for (GPUNode &node : graph.nodes) {
    if (current_slot(node) >= 0) {
      reads.append(&node);
    }
  }
  if (reads.is_empty()) {
    return {};
  }
  Vector<Vector<int>> deps(states.size());
  for (GPUNodeGraphOutputLink &writer : graph.outlink_frame_buffers) {
    const GPUNode &node = *writer.outlink->output->node;
    const int slot = std::get<int>(node.inputs.first()->next->constant_data);
    for (GPUNode &item : graph.nodes) {
      item.tag = GPU_NODE_TAG_NONE;
    }
    gpu_nodes_tag(&graph, writer.outlink, GPU_NODE_TAG_FRAME_BUFFER);
    for (const GPUNode *read : reads) {
      const int source = current_slot(*read);
      /* Vertex fields are published by the object before this zone is evaluated. */
      if ((read->tag & GPU_NODE_TAG_FRAME_BUFFER) &&
          states[slot].is_instance == states[source].is_instance) {
        deps[slot].append(source);
      }
    }
  }

  Vector<int> levels(states.size(), -1);
  bool progress;
  do {
    progress = false;
    for (const GPUFrameBufferState &state : states) {
      if (levels[state.slot] >= 0 || !state.valid || state.writers != 1) {
        continue;
      }
      int level = 0;
      for (const int source : deps[state.slot]) {
        if (levels[source] < 0) {
          level = -1;
          break;
        }
        level = std::max(level, levels[source] + 1);
      }
      if (level >= 0) {
        levels[state.slot] = level;
        progress = true;
      }
    }
  } while (progress);
  for (const GPUFrameBufferState &state : states) {
    if (state.valid && state.writers == 1 && levels[state.slot] < 0) {
      fprintf(stderr, "Vertex field '%s': cyclic or missing current source.\n", state.name.c_str());
    }
  }
  return levels;
}

}  // namespace blender::vertex_field
