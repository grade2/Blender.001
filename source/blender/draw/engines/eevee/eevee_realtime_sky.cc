/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup eevee
 */

#include "eevee_realtime_sky.hh"

#include <cmath>

#include "CLG_log.h"
#include "GPU_material.hh"
#include "GPU_state.hh"
#include "draw_pass.hh"

#include "eevee_instance.hh"

namespace blender::eevee {

static constexpr GPUSamplerState sky_sampler = {GPU_SAMPLER_FILTERING_LINEAR};

struct RealtimeSky::Table {
  enum Kind { Transmittance, Multiscatter, View } kind;
  Texture texture{"Sky.LUT"};
  float4 weather;
  float4 observer;
  float sun_z;
  Table *transmittance = nullptr;
  Table *multiscatter = nullptr;
  bool dirty = true;

  bool matches(Kind type, const GPURealtimeSky &sky, float elevation_sine) const
  {
    if (kind != type || float3(weather) != float3(sky.weather)) {
      return false;
    }
    if (kind == Transmittance) {
      return true;
    }
    if (weather.w != sky.weather.w) {
      return false;
    }
    /* Azimuth and disc settings only affect sampling. */
    return kind == Multiscatter || (observer.x == sky.observer.x && observer.w == sky.observer.w &&
                                    std::abs(sun_z - elevation_sine) < 1e-6f);
  }
};

RealtimeSky::RealtimeSky() = default;

RealtimeSky::~RealtimeSky()
{
  for (gpu::Shader *shader : {transmittance_, multiscatter_, view_}) {
    if (shader) {
      GPU_shader_free(shader);
    }
  }
}

void RealtimeSky::begin_sync()
{
  active_ = 0;
}

void RealtimeSky::bind(PassSimple &pass, GPUMaterial *material)
{
  for (GPUMaterialTexture &texture : GPU_material_textures(material)) {
    if (!texture.realtime_sky) {
      continue;
    }
    const GPURealtimeSky &sky = *texture.realtime_sky;
    const float3 direction = sky.sun ? World::sun_direction(*sky.sun) : float3(0.0f);
    const float sun_z = math::is_zero(direction) ? std::sin(sky.observer.y) : direction.z;

    /* Match layers independently. Two suns at different elevations only need two view
     * tables. The active prefix is already bound, so only recycle slots after it. */
    auto acquire = [&](Table::Kind kind, int2 size) -> Table & {
      int slot = -1;
      for (int i = 0; i < tables_.size(); i++) {
        if (tables_[i]->matches(kind, sky, sun_z)) {
          if (i < active_) {
            return *tables_[i];
          }
          slot = i;
          break;
        }
        if (i >= active_ && slot < 0 && tables_[i]->kind == kind) {
          slot = i;
        }
      }
      if (slot < 0) {
        slot = tables_.size();
        tables_.append(std::make_unique<Table>());
      }
      std::swap(tables_[slot], tables_[active_]);
      Table &table = *tables_[active_++];
      if (!table.texture.is_valid() || !table.matches(kind, sky, sun_z)) {
        table.kind = kind;
        table.weather = sky.weather;
        table.observer = sky.observer;
        table.sun_z = sun_z;
        table.dirty = true;
        table.texture.ensure_2d(gpu::TextureFormat::SFLOAT_16_16_16_16,
                                size,
                                GPU_TEXTURE_USAGE_SHADER_WRITE | GPU_TEXTURE_USAGE_SHADER_READ);
      }
      return table;
    };

    Table &t = acquire(Table::Transmittance, int2(256, 64));
    Table &m = acquire(Table::Multiscatter, int2(32));
    m.transmittance = &t;
    pass.bind_texture(sky.transmittance->sampler_name, t.texture, sky_sampler);
    pass.bind_texture(sky.scattering->sampler_name, m.texture, sky_sampler);
    if (sky.use_view) {
      Table &s = acquire(Table::View, sky.observer.w > 0.0f ? int2(384, 216) : int2(192, 108));
      s.transmittance = &t;
      s.multiscatter = &m;
      pass.bind_texture(sky.view->sampler_name, s.texture, sky_sampler);
    }
    else {
      /* Keep the unused sampler valid even if the backend retained the constant branch. */
      pass.bind_texture(sky.view->sampler_name, t.texture, sky_sampler);
    }
  }
}

void RealtimeSky::update(Manager &manager)
{
  tables_.resize(active_);
  /* The first use of a table is always preceded by its inputs in the active prefix. */
  for (const std::unique_ptr<Table> &entry : tables_) {
    Table &lut = *entry;
    if (!lut.dirty) {
      continue;
    }
    const char *names[] = {"eevee_realtime_sky_transmittance",
                           "eevee_realtime_sky_multiscatter",
                           "eevee_realtime_sky_view"};
    gpu::Shader **shaders[] = {&transmittance_, &multiscatter_, &view_};
    const char *name = names[lut.kind];
    gpu::Shader *&shader = *shaders[lut.kind];
    if (!shader) {
      shader = GPU_shader_create_from_info_name(name);
    }
    PassSimple pass{name};
    pass.shader_set(shader);
    pass.bind_image("lut_img", lut.texture);
    pass.push_constant("weather", lut.weather);
    if (lut.transmittance) {
      pass.bind_texture("transmittance_tx", lut.transmittance->texture, sky_sampler);
    }
    if (lut.multiscatter) {
      pass.bind_texture("multiscatter_tx", lut.multiscatter->texture, sky_sampler);
      pass.push_constant("observer", lut.observer);
      pass.push_constant("sun_z", lut.sun_z);
    }
    pass.dispatch(int3(math::divide_ceil(int2(lut.texture.size()), int2(8)), 1));
    pass.barrier(GPU_BARRIER_TEXTURE_FETCH | GPU_BARRIER_SHADER_IMAGE_ACCESS);
    manager.submit(pass);
    lut.dirty = false;
    CLOG_DEBUG(&Instance::log, "Sky LUT: %s", name);
  }
}

}  // namespace blender::eevee
