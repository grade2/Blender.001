/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_map.hh"
#include "GPU_storage_buffer.hh"
#include "GPU_vertex_field.hh"

#include "RE_eevee_material_frame_buffer.hh"

#include "draw_manager.hh"
#include "draw_pass.hh"

namespace blender::eevee {

class Instance;
struct MaterialFrameBufferTopology;

/** Shared vertex reads and private state for one compiled output zone. */
struct InstanceFieldBinding {
  GPUMaterial *material = nullptr;
  gpu::StorageBuf *buffer = nullptr;
  int2 mapping = int2(0);
  gpu::StorageBuf *state = nullptr;
};

/** GPU vertex evaluation resources live in the draw instance, not in cross-frame history. */
class MaterialFrameBuffer {
  struct NormalTarget {
    GPUMaterial *material;
    draw::Batch *geometry;
    draw::ResourceHandleRange handle;
    InstanceFieldBinding fields;
    gpu::StorageBuf *positions;
    int corners;
    int count;
  };
  Vector<NormalTarget> normal_targets_;

  struct ZoneTarget {
    NormalTarget draw;
    MaterialFrameBufferKey key;
    Vector<int> history_offsets;
    int records;
    int levels;
  };
  Vector<ZoneTarget> zones_;
  bool zones_evaluated_ = false;
  bool zones_captured_ = false;
  void draw_instances(Instance &inst, draw::View &view, const NormalTarget &target, int level);
  void evaluate_zones(Instance &inst, draw::View &view);

  struct Target {
    Vector<MaterialFrameBufferKey> keys;
    Vector<int> levels;
    Vector<GPUVertexFieldUsage> usage;
    int last_level;
    int current_base;
    int statistics_base;
    Vector<int2> history_offsets;
    int history_size;
    gpu::StorageBuf *history_data;
    int points_num;
    int corners_num;
    gpu::IndexBuf *owners;
    GPUMaterial *material;
    draw::Batch *geometry;
    draw::ResourceHandleRange handle;
    gpu::StorageBuf *vertex_data;
    gpu::StorageBuf *output;
  };

  MaterialFrameBufferHistory *history_ = nullptr;
  Map<uint32_t, std::unique_ptr<MaterialFrameBufferTopology>> topologies_;
  Vector<Target> targets_;
  Vector<gpu::StorageBuf *> point_buffers_;
  gpu::StorageBuf *zero_points_ = nullptr;
  gpu::StorageBuf *zero_vertices_ = nullptr;
  gpu::StorageBuf *partial_ = nullptr;
  bool captured_ = false;
  bool evaluated_ = false;

  void evaluate_level(Instance &inst, draw::View &view, Target &target, int level);
  void capture_history(const Target &target);
  void ensure_empty_buffers();

 public:
  MaterialFrameBuffer();
  ~MaterialFrameBuffer();
  MaterialFrameBufferTopology &topology_for(uint32_t object_uid, const Mesh &mesh, int slots);
  void set_history(MaterialFrameBufferHistory *history);
  void begin_frame(int frame);
  void begin_sync();
  void check_zone_count(const MaterialFrameBufferKey &zone, int count);
  void prepare_zone(const MaterialFrameBufferKey &key,
                    InstanceFieldBinding &fields,
                    draw::Batch &geometry,
                    draw::ResourceHandleRange handle,
                    int count, bool smooth);
  void bind_instance(draw::PassMain::Sub &pass, const InstanceFieldBinding &binding);
  void bind_normals(draw::PassMain::Sub &pass,
                    GPUMaterial *material,
                    draw::Batch &geometry,
                    draw::ResourceHandleRange handle,
                    const InstanceFieldBinding &fields,
                    Span<int4> fans,
                    int count,
                    draw::PassMain::Sub *depth_pass);
  void evaluate_normals(Instance &inst, draw::View &view);

  /** Add a regular material draw, supplying resources only to shader variants that use them. */
  void draw(draw::PassMain::Sub &pass,
            GPUMaterial *material,
            draw::Batch &geometry,
            draw::ResourceHandleRange handle,
            const MaterialFrameBufferKey &key = {},
            MaterialFrameBufferTopology *topology = nullptr,
            Span<int> corner_verts = {},
            Span<InstanceFieldBinding *> consumers = {},
            draw::PassMain::Sub *screen_pass = nullptr);

  void evaluate(Instance &inst, draw::View &view, bool before_shading);
  void finish_frame(bool canceled);
};

}  // namespace blender::eevee
