/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_span.hh"

namespace blender {
struct GPUMaterial;

struct GPUVertexFieldUsage {
  bool current_points = false;
  bool current_statistics = false;
  bool previous_points = false;
  bool previous_statistics = false;
};

Span<GPUVertexFieldUsage> GPU_vertex_field_usage(const GPUMaterial *material);

/** Empty for history-only graphs. Otherwise one evaluation level per slot; -1 is blocked. */
Span<int> GPU_vertex_field_levels(const GPUMaterial *material);

}  // namespace blender
