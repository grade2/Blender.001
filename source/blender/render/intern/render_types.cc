/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup render
 */

#include "render_types.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "BKE_colortools.hh"

#include "BLI_assert.hh"
#include "RE_compositor.hh"
#include "RE_engine.h"

#include "render_result.h"

#include "GPU_context.hh"
#include "GPU_dlss.hh"

#include "WM_api.hh"
#include "wm_window.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Render
 * \{ */

BaseRender::~BaseRender()
{
  if (engine) {
    RE_engine_free(engine);
  }

  render_result_free(result);

  /* Free GPU context after engine, which may need context for cleanup. */
  display.reset();

  BLI_rw_mutex_end(&resultmutex);
  BLI_mutex_end(&engine_draw_mutex);
}

Render::Render()
{
  display = std::make_shared<RenderDisplay>();
}

Render::~Render()
{
  RE_compositor_free(*this);

  BKE_curvemapping_free_data(&r.mblur_shutter_curve);

  render_result_free(pushedresult);
}

bool Render::prepare_viewlayer(ViewLayer *view_layer, Depsgraph *depsgraph)
{
  if (!prepare_viewlayer_cb) {
    return true;
  }

  return prepare_viewlayer_cb(prepare_vl_handle, view_layer, depsgraph);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name RenderDisplay
 * \{ */

RenderDisplay::~RenderDisplay()
{
  for (auto &entry : eevee_dlss_histories_) {
    gpu::dlss_feature_free(entry.second.feature);
  }
  free_gpu_context();

  display_update_cb = nullptr;
  current_scene_update_cb = nullptr;
  stats_draw_cb = nullptr;
  progress_cb = nullptr;
  draw_lock_cb = nullptr;
  test_break_cb = nullptr;
}

eevee::DLSSHistory &RenderDisplay::eevee_dlss_history_get(const unsigned int scene_uid,
                                                          const char *layer_name,
                                                          const char *view_name)
{
  return eevee_dlss_histories_[{scene_uid, layer_name, view_name}];
}

eevee::DLSSHistory *RE_eevee_dlss_history_get(RenderEngine *engine,
                                              const char *layer_name,
                                              const char *view_name)
{
  if (engine->flag & RE_ENGINE_PREVIEW) {
    return nullptr;
  }

  Render &render = *engine->re;
  return &render.display->eevee_dlss_history_get(
      render.scene->id.session_uid, layer_name, view_name);
}

eevee::MaterialFrameBufferHistory &RenderDisplay::eevee_material_frame_buffer_history_get(
    const unsigned int scene_uid, const char *layer_name, const char *view_name)
{
  return eevee_material_frame_buffer_histories_[{scene_uid, layer_name, view_name}];
}

eevee::MaterialFrameBufferHistory *RE_eevee_material_frame_buffer_get(
    RenderEngine *engine, const char *layer_name, const char *view_name)
{
  if (!engine || (engine->flag & RE_ENGINE_PREVIEW) || !engine->re) {
    return nullptr;
  }

  Render &render = *engine->re;
  return &render.display->eevee_material_frame_buffer_history_get(
      render.scene->id.session_uid, layer_name, view_name);
}

void RenderDisplay::free_gpu_context()
{
  if (blender_gpu_context) {
    WM_system_gpu_context_activate(system_gpu_context);
    GPU_context_active_set(static_cast<GPUContext *>(blender_gpu_context));
    GPU_context_discard(static_cast<GPUContext *>(blender_gpu_context));
    blender_gpu_context = nullptr;
  }

  if (system_gpu_context) {
    WM_system_gpu_context_dispose(system_gpu_context);
    system_gpu_context = nullptr;

    /* If in main thread, reset window context. */
    if (BLI_thread_is_main()) {
      wm_window_reset_drawable();
    }
  }
}

void RenderDisplay::ensure_system_gpu_context()
{
  BLI_assert(BLI_thread_is_main());

  if (system_gpu_context == nullptr) {
    /* Needs to be created in the main thread. */
    system_gpu_context = WM_system_gpu_context_create();
    /* The context is activated during creation, so release it here since the function should not
     * have context activation as a side effect. Then activate the drawable's context below. */
    if (system_gpu_context) {
      WM_system_gpu_context_release(system_gpu_context);
    }
    wm_window_reset_drawable();
  }
}

void *RenderDisplay::ensure_blender_gpu_context()
{
  BLI_assert(system_gpu_context != nullptr);
  if (blender_gpu_context == nullptr) {
    blender_gpu_context = GPU_context_create(nullptr, system_gpu_context);
  }
  return blender_gpu_context;
}

void RenderDisplay::display_update(RenderResult *render_result)
{
  if (display_update_cb) {
    display_update_cb(duh, render_result);
  }
}

void RenderDisplay::current_scene_update(Scene *scene)
{
  if (current_scene_update_cb) {
    current_scene_update_cb(suh, scene);
  }
}

void RenderDisplay::stats_draw(RenderStats *render_stats)
{
  if (stats_draw_cb) {
    stats_draw_cb(sdh, render_stats);
  }
}

void RenderDisplay::progress(float progress)
{
  if (progress_cb) {
    progress_cb(prh, progress);
  }
}

void RenderDisplay::draw_lock()
{
  if (draw_lock_cb) {
    draw_lock_cb(dlh, true);
  }
}
void RenderDisplay::draw_unlock()
{
  if (draw_lock_cb) {
    draw_lock_cb(dlh, false);
  }
}

bool RenderDisplay::test_break()
{
  if (!test_break_cb) {
    return false;
  }

  return test_break_cb(tbh);
}

/** \} */

namespace eevee {

void MaterialFrameBufferHistory::begin_frame(const int frame)
{
  if (frame_started_ && frame == frame_) {
    return;
  }

  previous_.clear();
  if (frame_started_ && committed_ && int64_t(frame) == int64_t(frame_) + 1) {
    previous_.swap(current_);
  }
  current_.clear();
  frame_ = frame;
  frame_started_ = true;
  committed_ = false;
}

const MaterialFrameBufferSnapshot *MaterialFrameBufferHistory::previous(
    const MaterialFrameBufferKey &key) const
{
  const auto it = previous_.find(key);
  return it == previous_.end() ? nullptr : &it->second;
}

void MaterialFrameBufferHistory::stage(const MaterialFrameBufferKey &key, Vector<float4> values)
{
  if (frame_started_ && !committed_) {
    MaterialFrameBufferSnapshot snapshot;
    if (key.buffer_type == 0) {
      double sum = 0.0;
      for (const float4 &value : values) {
        if (value.w == 0.0f) {
          continue;
        }
        if (snapshot.valid_count == 0) {
          snapshot.statistics.x = snapshot.statistics.y = value.x;
        }
        snapshot.statistics.x = std::min(snapshot.statistics.x, value.x);
        snapshot.statistics.y = std::max(snapshot.statistics.y, value.x);
        sum += value.x;
        snapshot.valid_count++;
      }
      if (snapshot.valid_count > 0) {
        snapshot.statistics.z = float(sum / snapshot.valid_count);
      }
    }
    snapshot.points = std::move(values);
    current_.insert_or_assign(key, std::move(snapshot));
  }
}

void MaterialFrameBufferHistory::commit()
{
  if (frame_started_) {
    committed_ = true;
  }
}

void MaterialFrameBufferHistory::discard()
{
  if (!committed_) {
    current_.clear();
  }
}

}  // namespace eevee

}  // namespace blender
