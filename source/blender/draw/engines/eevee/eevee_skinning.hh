/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <memory>
#include <optional>

#include "BLI_bounds_types.hh"
#include "BLI_map.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_sys_types.hh"
#include "GPU_shader.hh"

namespace blender {
struct Mesh;
struct Object;
namespace draw {
struct Batch;
}
namespace eevee {

class SkinningCache;

class SkinningModule {
 private:
  Map<uint, std::shared_ptr<SkinningCache>> current_, previous_;
  gpu::Shader *shader_ = nullptr;
  gpu::Shader *surface_shader_ = nullptr;
  gpu::Shader *shape_shader_ = nullptr;

 public:
  ~SkinningModule();
  void begin_sync();
  std::optional<Bounds<float3>> bounds(const Object &object) const;
  draw::Batch *batch(const Object &object, const Object &rig, const Mesh &mesh, draw::Batch *source);
  void end_sync();
};

}  // namespace eevee
}  // namespace blender
