/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include <string>

#include "BLI_array.hh"
#include "BLI_math_vector_types.hh"

namespace blender::bke {

/**
 * Load an absolute path as a #NodeTexImage3DSource without color or alpha conversion.
 * Voxels are RGBA, X fastest, Y from bottom to top, Z from the first slice. Atlas tiles
 * are counted in reading order from the top left. VDB uses the active index-space bounds.
 * On failure, return false, clear the output and set the error message.
 */
bool texture_3d_load(const char *path,
                     int source,
                     int columns,
                     int rows,
                     int slices,
                     const char *grid_name,
                     int3 &size,
                     Array<float> &rgba,
                     std::string &error);

}  // namespace blender::bke
