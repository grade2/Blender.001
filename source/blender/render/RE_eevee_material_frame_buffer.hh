/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup render
 *
 * CPU history for scoped EEVEE material frame-buffer point snapshots.
 */

#pragma once

#include <cstdint>
#include <map>
#include <tuple>
#include <string>

#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"

namespace blender {

struct RenderEngine;

namespace eevee {

/** Stable identity for one material frame-buffer point snapshot. */
struct MaterialFrameBufferKey {
  uint32_t object_uid = 0;
  uint32_t mesh_uid = 0;
  uint32_t material_uid = 0;
  int material_slot = 0;
  int zone_id = 0; /* Zero is reserved for the shared vertex domain. */
  std::string buffer_name;
  int buffer_type = 0;
  uint64_t topology_fingerprint = 0;
  uint64_t instance_hash = 0;

  friend bool operator<(const MaterialFrameBufferKey &a, const MaterialFrameBufferKey &b)
  {
    const auto fields = [](const MaterialFrameBufferKey &key) {
      return std::tie(key.object_uid,
                      key.mesh_uid,
                      key.material_uid,
                      key.material_slot,
                      key.zone_id,
                      key.buffer_name,
                      key.buffer_type,
                      key.topology_fingerprint,
                      key.instance_hash);
    };
    return fields(a) < fields(b);
  }
};

struct MaterialFrameBufferSnapshot {
  Vector<float4> points;
  float3 statistics = float3(0.0f);
  int valid_count = 0;
};

/** CPU typed point history. Render resources are intentionally not stored here. */
class MaterialFrameBufferHistory {
 public:
  /** Preserve the current transaction on same-frame evaluation; invalidate gaps and rewinds. */
  void begin_frame(int frame);
  void check_zone_count(const MaterialFrameBufferKey &zone, int count);
  /** XYZ stores the payload, W stores validity. Valid until the next distinct frame. */
  const MaterialFrameBufferSnapshot *previous(const MaterialFrameBufferKey &key) const;
  /** Whether the current frame can still accept writes. */
  bool needs_capture() const
  {
    return frame_started_ && !committed_;
  }
  void stage(const MaterialFrameBufferKey &key, MaterialFrameBufferSnapshot snapshot);
  /** Publish the staged snapshots for the next frame, at most once per frame. */
  void commit();
  /** Drop uncommitted snapshots without changing the previous-frame view. */
  void discard();

 private:
  int frame_ = 0;
  bool frame_started_ = false;
  bool committed_ = false;
  std::map<MaterialFrameBufferKey, MaterialFrameBufferSnapshot> previous_;
  std::map<MaterialFrameBufferKey, MaterialFrameBufferSnapshot> current_;
};

}  // namespace eevee

/** Borrow a final render job's history for its scene, layer and view. */
eevee::MaterialFrameBufferHistory *RE_eevee_material_frame_buffer_get(
    RenderEngine *engine, const char *layer_name, const char *view_name);

}  // namespace blender
