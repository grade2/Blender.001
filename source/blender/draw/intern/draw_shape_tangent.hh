/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cmath>

#include "BKE_attribute.hh"
#include "DNA_mesh_types.h"

namespace blender::draw {

/** Marks a rest tangent buffer whose animated directions are reconstructed by skinning. */
inline constexpr char shape_tangent_alias[] = "shape_tangent_rest";

inline float shape_uv_area(const Span<float2> uv, const int start)
{
  const float2 a = uv[start + 1] - uv[start];
  const float2 b = uv[start + 2] - uv[start];
  return a.x * b.y - a.y * b.x;
}

inline bool shape_tangent_supported(const Mesh &mesh, const StringRef layer)
{
  if (layer.is_empty() || layer != mesh.default_uv_map_name() ||
      int64_t(mesh.corners_num) * sizeof(float4) > 128 * 1024 * 1024)
  {
    return false;
  }
  const auto attr = mesh.attributes().lookup<float2>(layer, bke::AttrDomain::Corner);
  if (!attr || !attr.varray.is_span()) {
    return false;
  }
  const Span<float2> uv = attr.varray.get_internal_span();
  for (int i = 0; i < mesh.corners_num; i += 3) {
    const float area = shape_uv_area(uv, i);
    if (!std::isfinite(area) || std::abs(area) < 1e-20f) {
      return false;
    }
  }
  return true;
}

}  // namespace blender::draw
