/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <memory>

namespace blender::gpu {
class StorageBuf;
}

namespace blender::draw {
struct ObjectRef;
class View;
}  // namespace blender::draw

namespace blender::eevee {
class Instance;

class WorldIrradiance {
 private:
  struct State;
  Instance &inst_;
  std::unique_ptr<State> state_;
  gpu::StorageBuf *query_table_ = nullptr;
  gpu::StorageBuf *query_cache_ = nullptr;
  gpu::StorageBuf *query_params_ = nullptr;
  gpu::StorageBuf *empty_query_ = nullptr;

 public:
  explicit WorldIrradiance(Instance &inst);
  ~WorldIrradiance();
  void begin_sync();
  void sync_mesh(draw::ObjectRef &object);
  void sync_light(const draw::ObjectRef &object);
  void update();
  template<typename Pass> void bind_resources(Pass &pass)
  {
    pass.bind_ssbo("irradiance_cell_table", &query_table_);
    pass.bind_ssbo("irradiance_cache", &query_cache_);
    pass.bind_ssbo("irradiance_params", &query_params_);
  }
  void resolve(draw::View &view);
};
}  // namespace blender::eevee
