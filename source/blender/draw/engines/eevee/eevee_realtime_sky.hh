/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <memory>

#include "BLI_vector.hh"
#include "draw_manager.hh"

namespace blender::eevee {

/** Each view retains only the tables used by its current world, across material rebuilds. */
class RealtimeSky {
  struct Table;
  Vector<std::unique_ptr<Table>, 0> tables_;
  int active_ = 0;
  gpu::Shader *transmittance_ = nullptr;
  gpu::Shader *multiscatter_ = nullptr;
  gpu::Shader *view_ = nullptr;

 public:
  RealtimeSky();
  ~RealtimeSky();

  void begin_sync();
  void bind(draw::PassSimple &pass, GPUMaterial *material);
  void update(draw::Manager &manager);
};

}  // namespace blender::eevee
