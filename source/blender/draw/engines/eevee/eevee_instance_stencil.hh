/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_vector_set.hh"
#include "DRW_render.hh"
#include "DRW_gpu_wrapper.hh"
#include "NOD_instance_stencil.hh"
#include "draw_pass.hh"

namespace blender::eevee {

using draw::Framebuffer;
using draw::PassMain;
using draw::View;

class Instance;

struct InstanceStencilSettings {
  nodes::instance_stencil::Mode mode = nodes::instance_stencil::None;
  uint8_t reference = 1;
  bool cull_back = false;
  bool isolate_root = false;
  float max_distance = 0.0f;
  int queue = 0;
  bool nearest = false;
};

/** Two ordered groups per view. Only the private attachment receives stencil writes. */
class InstanceStencil {
 private:
  draw::PassSortable pass_{"Forward.InstanceStencil"};
  VectorSet<std::pair<const Object *, uint8_t>> references_;
  bool has_writers_ = false;
  bool has_overlays_ = false;
  bool has_layer_depth_ = false;
  Framebuffer framebuffer_{"InstanceStencil"};

 public:
  void sync();
  PassMain::Sub *add(Instance &inst,
                     const Object *ob,
                     const char *name,
                     InstanceStencilSettings settings,
                     bool back_faces_only,
                     PassMain::Sub *&depth_pass);
  void render(Instance &inst,
              View &view,
              int2 extent,
              gpu::Texture *depth,
              Framebuffer &original,
              gpu::Texture *red,
              gpu::Texture *green,
              gpu::Texture *blue,
              gpu::Texture *alpha);
};

}  // namespace blender::eevee
