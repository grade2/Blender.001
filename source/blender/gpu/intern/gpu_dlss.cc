/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "GPU_dlss.hh"

#ifdef WITH_NVIDIA_NGX
#  include <array>
#  include <cmath>
#  include <mutex>

#  include "BLI_set.hh"
#  include "CLG_log.h"
#  include "GPU_context.hh"
#  include "GHOST_NGX.hh"
#  include "vk_backend.hh"
#  include "vk_context.hh"
#  include "vk_framebuffer.hh"
#  include "vk_texture.hh"

#  include <nvsdk_ngx_helpers.h>
#  include <nvsdk_ngx_helpers_vk.h>
#  include <windows.h>
#endif

namespace blender::gpu {

#ifdef WITH_NVIDIA_NGX

static CLG_LogRef LOG = {"gpu.vulkan.dlss"};

struct DLSSFeature {
  NVSDK_NGX_Handle *handle = nullptr;
  int2 render_extent;
  int2 output_extent;
  TimelineValue last_use = 0;
};

/* NGX and its mutable parameter map are shared by contexts on the Vulkan device.
 * Never hold this mutex while waiting for the submission thread to record NGX commands. */
static struct NGXState {
  std::mutex mutex;
  VKDevice *device = nullptr;
  NVSDK_NGX_Parameter *parameters = nullptr;
  Set<DLSSFeature *> features;
  bool attempted = false;
  bool initialized = false;
  bool available = false;
} ngx;

static bool ngx_ok(NVSDK_NGX_Result result, const char *operation)
{
  if (NVSDK_NGX_SUCCEED(result)) {
    return true;
  }
  CLOG_WARN(&LOG, "NGX %s failed: 0x%x", operation, unsigned(result));
  return false;
}

static VKContext *active_vk_context()
{
  return GPU_backend_get_type() == GPU_BACKEND_VULKAN ? VKContext::get() : nullptr;
}

static bool initialize_locked()
{
  if (ngx.attempted) {
    return ngx.available;
  }
  ngx.attempted = true;
  NGXDataPath data_path;
  if (!ngx_data_path_get(data_path)) {
    CLOG_WARN(&LOG, "NGX has no writable application data location");
    return false;
  }
  VKDevice &device = *ngx.device;
  ngx.initialized = ngx_ok(NVSDK_NGX_VULKAN_Init_with_ProjectID(ngx_project.ProjectId,
                                                              ngx_project.EngineType,
                                                              ngx_project.EngineVersion,
                                                              data_path.data(),
                                                              device.instance_get(),
                                                              device.physical_device_get(),
                                                              device.vk_handle(),
                                                              volk::vkGetInstanceProcAddr,
                                                              volk::vkGetDeviceProcAddr),
                           "initialization");
  if (!ngx.initialized ||
      !ngx_ok(NVSDK_NGX_VULKAN_GetCapabilityParameters(&ngx.parameters), "capability query"))
  {
    return false;
  }

  int available = 0;
  int driver_update = 0;
  NVSDK_NGX_Parameter_GetI(
      ngx.parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &driver_update);
  if (driver_update ||
      !ngx_ok(NVSDK_NGX_Parameter_GetI(
                  ngx.parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available),
              "Super Resolution capability query") ||
      !available)
  {
    CLOG_INFO(&LOG, "NGX Super Resolution unavailable (driver update: %d)", driver_update);
    return false;
  }
  ngx.available = true;
  CLOG_INFO(&LOG, "NGX Super Resolution available");
  return true;
}

void vk_dlss_device_init(VKDevice &device, bool extensions_enabled)
{
  std::scoped_lock lock(ngx.mutex);
  BLI_assert(ngx.device == nullptr);
  if (extensions_enabled) {
    ngx.device = &device;
  }
}

void vk_dlss_device_deinit(VKDevice &device)
{
  std::scoped_lock lock(ngx.mutex);
  if (ngx.device != &device) {
    return;
  }
  /* The submission thread has drained the Vulkan device. Owners may still hold wrappers. */
  for (DLSSFeature *feature : ngx.features) {
    ngx_ok(NVSDK_NGX_VULKAN_ReleaseFeature(feature->handle), "release");
    feature->handle = nullptr;
  }
  ngx.features.clear();
  if (ngx.parameters != nullptr) {
    ngx_ok(NVSDK_NGX_VULKAN_DestroyParameters(ngx.parameters), "parameter destruction");
    ngx.parameters = nullptr;
  }
  if (ngx.initialized) {
    ngx_ok(NVSDK_NGX_VULKAN_Shutdown1(device.vk_handle()), "shutdown");
  }
  ngx.device = nullptr;
  ngx.initialized = false;
  ngx.available = false;
  ngx.attempted = false;
}

static NVSDK_NGX_PerfQuality_Value ngx_quality(DLSSQuality quality)
{
  switch (quality) {
    case DLSSQuality::Quality:
      return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    case DLSSQuality::Balanced:
      return NVSDK_NGX_PerfQuality_Value_Balanced;
    case DLSSQuality::Performance:
      return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case DLSSQuality::UltraPerformance:
      return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
  }
  BLI_assert_unreachable();
  return NVSDK_NGX_PerfQuality_Value_MaxQuality;
}

bool dlss_supported()
{
  if (active_vk_context() == nullptr) {
    return false;
  }
  std::scoped_lock lock(ngx.mutex);
  return ngx.device != nullptr && initialize_locked();
}

bool dlss_optimal_size(int2 output_extent, DLSSQuality quality, int2 &render_extent)
{
  if (output_extent.x <= 0 || output_extent.y <= 0 || !dlss_supported()) {
    return false;
  }
  std::scoped_lock lock(ngx.mutex);
  unsigned int w = 0, h = 0, max_w = 0, max_h = 0, min_w = 0, min_h = 0;
  float sharpness = 0.0f;
  if (!ngx_ok(NGX_DLSS_GET_OPTIMAL_SETTINGS(ngx.parameters,
                                            output_extent.x,
                                            output_extent.y,
                                            ngx_quality(quality),
                                            &w,
                                            &h,
                                            &max_w,
                                            &max_h,
                                            &min_w,
                                            &min_h,
                                            &sharpness),
              "optimal size query") ||
      w == 0 || h == 0 || w > uint(output_extent.x) || h > uint(output_extent.y))
  {
    return false;
  }
  render_extent = int2(int(w), int(h));
  return true;
}

static TimelineValue submit_native(VKContext &context,
                                   VKNativeCommandRecorder record,
                                   void *data)
{
  return context.flush_render_graph(RenderGraphFlushFlags::SUBMIT |
                                        RenderGraphFlushFlags::WAIT_FOR_SUBMISSION |
                                        RenderGraphFlushFlags::RENEW_RENDER_GRAPH,
                                    VK_PIPELINE_STAGE_NONE,
                                    VK_NULL_HANDLE,
                                    VK_NULL_HANDLE,
                                    VK_NULL_HANDLE,
                                    record,
                                    data);
}

DLSSFeature *dlss_feature_create(int2 render_extent, int2 output_extent, DLSSQuality quality)
{
  VKContext *context = active_vk_context();
  if (context == nullptr || render_extent.x <= 0 || render_extent.y <= 0 ||
      output_extent.x < render_extent.x || output_extent.y < render_extent.y || !dlss_supported())
  {
    return nullptr;
  }

  struct Creation {
    NVSDK_NGX_DLSS_Create_Params parameters{};
    NVSDK_NGX_Handle *handle = nullptr;
    bool succeeded = false;
  } creation;
  creation.parameters.Feature = {uint(render_extent.x),
                                 uint(render_extent.y),
                                 uint(output_extent.x),
                                 uint(output_extent.y),
                                 ngx_quality(quality)};
  creation.parameters.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
                                             NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                             NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
  const TimelineValue timeline = submit_native(
      *context,
      [](VkCommandBuffer commands, void *data) {
        Creation &creation = *static_cast<Creation *>(data);
        std::scoped_lock lock(ngx.mutex);
        creation.succeeded = ngx_ok(NGX_VULKAN_CREATE_DLSS_EXT1(ngx.device->vk_handle(),
                                                                commands,
                                                                1,
                                                                1,
                                                                &creation.handle,
                                                                ngx.parameters,
                                                                &creation.parameters),
                                     "feature creation");
      },
      &creation);
  /* Allow the one-time initialization GPU commands to complete before the first evaluation. */
  ngx.device->wait_for_timeline(timeline);
  if (!creation.succeeded || creation.handle == nullptr) {
    return nullptr;
  }
  DLSSFeature *feature = new DLSSFeature{creation.handle, render_extent, output_extent, timeline};
  std::scoped_lock lock(ngx.mutex);
  ngx.features.add(feature);
  return feature;
}

static VKTexture *validate_texture(Texture *texture, int2 extent, bool output)
{
  if (texture == nullptr || texture->type_get() != GPU_TEXTURE_2D || texture->is_texture_view() ||
      texture->mip_count() != 1 || texture->width_get() != extent.x ||
      texture->height_get() != extent.y)
  {
    return nullptr;
  }
  VKTexture *vk_texture = static_cast<VKTexture *>(texture);
  const VkImageUsageFlags usage = output ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
  return (vk_texture->vk_image_usage_get() & usage) ? vk_texture : nullptr;
}

bool dlss_evaluate(DLSSFeature *feature, const DLSSFrame &frame)
{
  VKContext *context = active_vk_context();
  if (context == nullptr || feature == nullptr || feature->handle == nullptr ||
      !std::isfinite(frame.jitter.x) || !std::isfinite(frame.jitter.y))
  {
    return false;
  }
  std::array<VKTexture *, 4> textures = {
      validate_texture(frame.color, feature->render_extent, false),
      validate_texture(frame.depth, feature->render_extent, false),
      validate_texture(frame.motion_vectors, feature->render_extent, false),
      validate_texture(frame.output, feature->output_extent, true),
  };
  if (!textures[0] || !textures[1] || !textures[2] || !textures[3] ||
      textures[0] == textures[3] ||
      textures[0]->device_format_get() != TextureFormat::SFLOAT_16_16_16_16 ||
      (textures[1]->device_format_get() != TextureFormat::SFLOAT_32 &&
       textures[1]->device_format_get() != TextureFormat::SFLOAT_32_DEPTH) ||
      textures[2]->device_format_get() != TextureFormat::SFLOAT_16_16 ||
      textures[3]->device_format_get() != TextureFormat::SFLOAT_16_16_16_16)
  {
    CLOG_WARN(&LOG, "Invalid input or output textures for NGX Super Resolution");
    return false;
  }

  if (context->has_active_framebuffer()) {
    VKFrameBuffer &framebuffer = *context->active_framebuffer_get();
    if (framebuffer.is_rendering()) {
      framebuffer.rendering_end(*context);
    }
  }

  struct Evaluation {
    NVSDK_NGX_Handle *handle;
    NVSDK_NGX_VK_DLSS_Eval_Params parameters{};
    bool succeeded = false;
  } evaluation{feature->handle};
  std::array<NVSDK_NGX_Resource_VK, 4> resources;
  for (int i = 0; i < int(textures.size()); i++) {
    VKTexture &texture = *textures[i];
    const bool output = i == 3;
    const VkImageAspectFlags aspect = to_vk_image_aspect_flag_bits(texture.device_format_get());
    const VkImage image = texture.vk_image_handle();
    const VKImageViewFlags flags = VKImageViewFlags::NO_SWIZZLING |
                                   (output ? VKImageViewFlags::FOR_STORAGE_IMAGE :
                                             VKImageViewFlags::DEFAULT);
    const VKImageView &view = texture.image_view_get(VKImageViewArrayed::NOT_ARRAYED, flags);
    resources[i] = NVSDK_NGX_Create_ImageView_Resource_VK(view.vk_handle(),
                                                         image,
                                                         {aspect, 0, 1, 0, 1},
                                                         view.vk_format(),
                                                         texture.width_get(),
                                                         texture.height_get(),
                                                         output);
    /* The graph owns the image references and tracks NGX reads/writes across submissions. */
    context->render_graph().add_node(render_graph::VKSynchronizationCreateInfo{
        image,
        output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        aspect,
        VkAccessFlags(output ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT)});
  }
  evaluation.parameters.Feature.pInColor = &resources[0];
  evaluation.parameters.pInDepth = &resources[1];
  evaluation.parameters.pInMotionVectors = &resources[2];
  evaluation.parameters.Feature.pInOutput = &resources[3];
  evaluation.parameters.InJitterOffsetX = frame.jitter.x;
  evaluation.parameters.InJitterOffsetY = frame.jitter.y;
  evaluation.parameters.InRenderSubrectDimensions = {uint(feature->render_extent.x),
                                                     uint(feature->render_extent.y)};
  evaluation.parameters.InReset = frame.reset ? 1 : 0;
  evaluation.parameters.InMVScaleX = 1.0f;
  evaluation.parameters.InMVScaleY = 1.0f;
  evaluation.parameters.InPreExposure = 1.0f;
  evaluation.parameters.InExposureScale = 1.0f;
  feature->last_use = submit_native(
      *context,
      [](VkCommandBuffer commands, void *data) {
        Evaluation &evaluation = *static_cast<Evaluation *>(data);
        std::scoped_lock lock(ngx.mutex);
        evaluation.succeeded = ngx_ok(NGX_VULKAN_EVALUATE_DLSS_EXT(
                                          commands, evaluation.handle, ngx.parameters,
                                          &evaluation.parameters),
                                      "evaluation");
      },
      &evaluation);
  return evaluation.succeeded;
}

void dlss_feature_free(DLSSFeature *feature)
{
  if (feature == nullptr) {
    return;
  }
  std::scoped_lock lock(ngx.mutex);
  if (feature->handle != nullptr) {
    ngx.device->wait_for_timeline(feature->last_use);
    ngx_ok(NVSDK_NGX_VULKAN_ReleaseFeature(feature->handle), "release");
    ngx.features.remove(feature);
  }
  delete feature;
}

#else

bool dlss_supported()
{
  return false;
}

bool dlss_optimal_size(int2 /*output_extent*/, DLSSQuality /*quality*/, int2 & /*render_extent*/)
{
  return false;
}

DLSSFeature *dlss_feature_create(int2 /*render_extent*/, int2 /*output_extent*/, DLSSQuality /*quality*/)
{
  return nullptr;
}

bool dlss_evaluate(DLSSFeature * /*feature*/, const DLSSFrame & /*frame*/)
{
  return false;
}

void dlss_feature_free(DLSSFeature * /*feature*/) {}

#endif

}  // namespace blender::gpu
