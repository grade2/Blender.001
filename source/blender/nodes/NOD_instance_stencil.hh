/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>

namespace blender::nodes::instance_stencil {

/* Instance Output uses custom1 bits 0..2 for culling and transparency order. */
enum Mode : int16_t { None = 0, Write = 1 << 3, Test = 1 << 4, Occlude = Write | Test };
/* custom2 bit zero remains the opt-out for smooth normals. */
constexpr int nearest = 1 << 1;
constexpr int reference_shift = 5;
constexpr int reference_mask = 0xff << reference_shift;
constexpr int cull_back = 1 << 13;
constexpr int isolate_root = 1 << 14;

inline Mode mode(const int flags)
{
  return Mode(flags & (Write | Test));
}

inline uint8_t reference(const int flags)
{
  /* Zero is the clear value. Old files have all bits unset. */
  const int value = (flags & reference_mask) >> reference_shift;
  return value == 0 ? 1 : value;
}

}  // namespace blender::nodes::instance_stencil
