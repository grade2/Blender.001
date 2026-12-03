/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DNA_node_types.h"
#include "DNA_object_types.h"

#include "BLI_string.hh"

#include "GPU_shader.hh"

#include "COM_context.hh"
#include "COM_render_context.hh"
#include "COM_static_cache_manager.hh"
#include "COM_viewport_camera.hh"

namespace blender::compositor {

Context::Context(StaticCacheManager &cache_manager,
                 bke::ComputeContextCache &compute_context_cache)
    : cache_manager_(cache_manager), compute_context_cache_(compute_context_cache) {};

Object *ViewportCamera::socket_object()
{
  /* Socket logs can retain the pointer after evaluation. Only the identity is persistent;
   * the matrices and camera parameters belong to the individual draw context. */
  static Object object{};
  static const bool initialized = [] {
    STRNCPY(object.id.name, "OBViewport Camera");
    return true;
  }();
  UNUSED_VARS(initialized);
  return &object;
}

Object *Context::get_active_camera() const
{
  return this->get_scene().camera;
}

const ViewportCamera *Context::get_viewport_camera() const
{
  return nullptr;
}

Result Context::get_pass(const Scene * /*scene*/, int /*view_layer*/, const char * /*name*/)
{
  compositor::Result invalid_pass = this->create_result(compositor::ResultType::Color);
  invalid_pass.allocate_invalid();
  return invalid_pass;
}

const RenderData &Context::get_render_data() const
{
  return this->get_scene().r;
}

StringRef Context::get_view_name() const
{
  return "";
}

ResultPrecision Context::get_precision() const
{
  return ResultPrecision::Full;
}

void Context::populate_meta_data_for_pass(const Scene * /*scene*/,
                                          int /*view_layer_id*/,
                                          const char * /*pass_name*/,
                                          MetaData & /*meta_data*/) const
{
}

RenderContext *Context::render_context() const
{
  return nullptr;
}

bool Context::is_viewport() const
{
  return false;
}

nodes::eval_log::NodesEvalLog *Context::nodes_evaluation_log() const
{
  return nullptr;
}

bool Context::supports_canceling() const
{
  return false;
}

bool Context::is_canceled() const
{
  return false;
}

float Context::get_render_percentage() const
{
  return get_render_data().size / 100.0f;
}

int Context::get_frame_number() const
{
  return get_render_data().cfra;
}

float Context::get_time() const
{
  const float frame_number = float(get_frame_number());
  const float frame_rate = float(get_render_data().frs_sec) /
                           float(get_render_data().frs_sec_base);
  return frame_number / frame_rate;
}

eCompositorDenoiseQuality Context::get_denoise_quality() const
{
  if (this->render_context()) {
    return static_cast<eCompositorDenoiseQuality>(
        this->get_render_data().compositor_denoise_final_quality);
  }

  return static_cast<eCompositorDenoiseQuality>(
      this->get_render_data().compositor_denoise_preview_quality);
}

gpu::Shader *Context::get_shader(const char *info_name, ResultPrecision precision)
{
  return cache_manager().cached_shaders.get(info_name, precision);
}

gpu::Shader *Context::get_shader(const char *info_name)
{
  return get_shader(info_name, get_precision());
}

Result Context::create_result(ResultType type, ResultPrecision precision)
{
  return Result(*this, type, precision);
}

Result Context::create_result(ResultType type)
{
  return create_result(type, get_precision());
}

StaticCacheManager &Context::cache_manager()
{
  return cache_manager_;
}

bke::ComputeContextCache &Context::compute_context_cache() const
{
  return compute_context_cache_;
}

const Strip *Context::get_strip() const
{
  return nullptr;
}

}  // namespace blender::compositor
