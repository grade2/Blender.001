/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <bit>
#include <cmath>
#include <cstring>
#include <optional>

#include "BLI_bounds_types.hh"
#include "BLI_math_vector.hh"
#include "BLI_vector.hh"

namespace blender::eevee {

/** Positive, normalized linear skinning is a convex combination of the contributing
 * bone transforms. Their union therefore bounds the result without a GPU readback. */
class SkinningBounds {
  Vector<float3> positions_;
  Vector<std::optional<Bounds<float3>>> bones_;

 public:
  std::optional<Bounds<float3>> evaluate(const Span<float3> positions,
                                         const Span<uint> weights,
                                         const int corners,
                                         const Span<float4> rows,
                                         const bool binding_changed,
                                         const Bounds<float3> &delta)
  {
    const int count = int(rows.size() / 3);
    if (binding_changed || bones_.size() != count + 1 || positions_.size() != positions.size() ||
        std::memcmp(positions_.data(), positions.data(), positions.size_in_bytes()) != 0)
    {
      positions_ = Vector<float3>(positions);
      bones_.clear();
      bones_.resize(count + 1);
      auto include = [&](const int slot, const float3 &p) {
        auto &box = bones_[slot];
        if (!box) {
          box.emplace(p);
        }
        else {
          box->min = math::min(box->min, p);
          box->max = math::max(box->max, p);
        }
      };
      for (const int i : positions.index_range()) {
        float total = 0;
        const uint end = weights[corners + i + 1];
        for (uint j = weights[corners + i]; j < end; j += 2) {
          include(weights[j], positions[i]);
          total += std::bit_cast<float>(weights[j + 1]);
        }
        /* The compute shader leaves vertices below its weight threshold in mesh space. */
        if (total <= 0.0001f) {
          include(count, positions[i]);
        }
      }
    }

    std::optional<Bounds<float3>> result;
    for (const int slot : bones_.index_range()) {
      if (!bones_[slot]) {
        continue;
      }
      const float3 lo = bones_[slot]->min + delta.min;
      const float3 hi = bones_[slot]->max + delta.max;
      Bounds<float3> box(lo, hi);
      if (slot != count) {
        for (int axis = 0; axis < 3; axis++) {
          const float4 &row = rows[slot * 3 + axis];
          const float3 a = row.xyz() * lo;
          const float3 b = row.xyz() * hi;
          box.min[axis] = row.w + math::reduce_add(math::min(a, b));
          box.max[axis] = row.w + math::reduce_add(math::max(a, b));
        }
      }
      for (int axis = 0; axis < 3; axis++) {
        if (!std::isfinite(box.min[axis]) || !std::isfinite(box.max[axis])) {
          return std::nullopt;
        }
      }
      if (!result) {
        result = box;
      }
      else {
        result->min = math::min(result->min, box.min);
        result->max = math::max(result->max, box.max);
      }
    }
    return result;
  }
};

}  // namespace blender::eevee
