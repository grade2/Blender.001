/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup render
 */

#pragma once

#include <limits>

#include "BLI_math_vector_types.hh"

namespace blender {

struct Object;
struct RenderEngine;

namespace gpu {
struct DLSSFeature;
}

namespace eevee {

/** Final render DLSS state for one scene, layer and view. The render job owns the feature. */
struct DLSSHistory {
  gpu::DLSSFeature *feature = nullptr;
  int2 render_extent = {};
  int2 output_extent = {};
  int quality = -1;
  int transparency_noise = 0;
  int frame = std::numeric_limits<int>::min();
  const Object *camera = nullptr;
  bool failed = false;
  bool ray_reconstruction = false;
};

}  // namespace eevee

/** Borrow the current scene/layer/view history for a final render, or null for a preview. */
eevee::DLSSHistory *RE_eevee_dlss_history_get(RenderEngine *engine,
                                              const char *layer_name,
                                              const char *view_name);

}  // namespace blender
