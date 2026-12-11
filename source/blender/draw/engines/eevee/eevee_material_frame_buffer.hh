/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "GPU_storage_buffer.hh"

#include "RE_eevee_material_frame_buffer.hh"

#include "draw_manager.hh"
#include "draw_pass.hh"

namespace blender::eevee {

class Instance;

/** GPU vertex evaluation resources live in the draw instance, not in cross-frame history. */
class MaterialFrameBuffer {
  struct Target {
    Vector<MaterialFrameBufferKey> keys;
    Vector<bool> writable;
    int points_num;
    int corners_num;
    GPUMaterial *material;
    draw::Batch *geometry;
    draw::ResourceHandleRange handle;
    gpu::StorageBuf *vertex_data;
    gpu::StorageBuf *output;
  };

  MaterialFrameBufferHistory *history_ = nullptr;
  Vector<Target> targets_;
  Vector<gpu::StorageBuf *> point_buffers_;
  gpu::StorageBuf *zero_points_ = nullptr;
  gpu::StorageBuf *zero_vertices_ = nullptr;
  bool captured_ = false;

 public:
  ~MaterialFrameBuffer();
  void set_history(MaterialFrameBufferHistory *history);
  void begin_frame(int frame);
  void begin_sync();
  bool has_history() const;

  /** Add a regular material draw, supplying resources only to shader variants that use them. */
  void draw(draw::PassMain::Sub &pass,
            GPUMaterial *material,
            draw::Batch &geometry,
            draw::ResourceHandleRange handle,
            const MaterialFrameBufferKey &key = {},
            int points_num = 0,
            Span<int> corner_verts = {},
            Span<int> point_corners = {},
            int corners_num = 0,
            Span<int2> adjacency = {},
            Span<int> neighbors = {});

  void evaluate(Instance &inst, draw::View &view);
  void finish_frame(bool canceled);
};

}  // namespace blender::eevee
