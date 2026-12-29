/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_math_vector_types.hh"
#include "DNA_key_types.h"

namespace blender {
struct Object;
struct Mesh;
namespace bke {

/** Called only for objects already eligible for EEVEE GPU armature deformation. */
bool use_gpu_shape_keys(const Object &object, const Mesh &mesh);

/** Mesh coordinates, before masking or applying the slider. Both blocks must cover vertex. */
inline float3 shape_key_delta(const KeyBlock &block, const KeyBlock &relative, const int vertex)
{
  return static_cast<const float3 *>(block.data)[vertex] -
         static_cast<const float3 *>(relative.data)[vertex];
}

}  // namespace bke
}  // namespace blender
