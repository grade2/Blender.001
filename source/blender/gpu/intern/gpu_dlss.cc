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
#  ifdef WITH_NVIDIA_NGX_RR
#    include <nvsdk_ngx_helpers_dlssd_vk.h>
#  endif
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
  bool ray_reconstruction = false;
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
  bool sr_extensions_enabled = false;
#ifdef WITH_NVIDIA_NGX_RR
  NVSDK_NGX_Parameter *rr_parameters = nullptr;
  bool rr_extensions_enabled = false;
  bool rr_available = false;
#endif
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

static void initialize_locked()
{
  if (ngx.attempted) {
    return;
  }
  ngx.attempted = true;
  NGXDataPath data_path;
  if (!ngx_data_path_get(data_path)) {
    CLOG_WARN(&LOG, "NGX has no writable application data location");
    return;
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
                                                              volk::vkGetDeviceProcAddr,
                                                              nullptr),
                           "initialization");
  if (!ngx.initialized) {
    return;
  }

  if (ngx.sr_extensions_enabled &&
      ngx_ok(NVSDK_NGX_VULKAN_GetCapabilityParameters(&ngx.parameters), "capability query"))
  {
    int available = 0;
    int driver_update = 0;
    NVSDK_NGX_Parameter_GetI(
        ngx.parameters, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &driver_update);
    ngx.available = !driver_update &&
                    ngx_ok(NVSDK_NGX_Parameter_GetI(
                               ngx.parameters, NVSDK_NGX_Parameter_SuperSampling_Available, &available),
                           "Super Resolution capability query") &&
                    available;
    if (ngx.available) {
      CLOG_INFO(&LOG, "NGX Super Resolution available");
    }
    else {
      CLOG_INFO(&LOG, "NGX Super Resolution unavailable (driver update: %d)", driver_update);
    }
  }
#ifdef WITH_NVIDIA_NGX_RR
  if (ngx.rr_extensions_enabled &&
      ngx_ok(NVSDK_NGX_VULKAN_GetCapabilityParameters(&ngx.rr_parameters), "RR capability query"))
  {
    int available = 0;
    int driver_update = 0;
    NVSDK_NGX_Parameter_GetI(ngx.rr_parameters,
                           NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver,
                           &driver_update);
    ngx.rr_available = !driver_update &&
                       ngx_ok(NVSDK_NGX_Parameter_GetI(
                                  ngx.rr_parameters,
                                  NVSDK_NGX_Parameter_SuperSamplingDenoising_Available,
                                  &available),
                              "Ray Reconstruction capability query") &&
                       available;
    if (ngx.rr_available) {
      CLOG_INFO(&LOG, "NGX Ray Reconstruction available");
    }
    else {
      CLOG_INFO(&LOG, "NGX Ray Reconstruction unavailable (driver update: %d)", driver_update);
    }
  }
#endif
}

void vk_dlss_device_init(VKDevice &device, bool sr_extensions_enabled, bool rr_extensions_enabled)
{
  std::scoped_lock lock(ngx.mutex);
  BLI_assert(ngx.device == nullptr);
  ngx.sr_extensions_enabled = sr_extensions_enabled;
#ifdef WITH_NVIDIA_NGX_RR
  ngx.rr_extensions_enabled = rr_extensions_enabled;
#endif
  if (sr_extensions_enabled || rr_extensions_enabled) {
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
#ifdef WITH_NVIDIA_NGX_RR
  if (ngx.rr_parameters != nullptr) {
    ngx_ok(NVSDK_NGX_VULKAN_DestroyParameters(ngx.rr_parameters), "RR parameter destruction");
    ngx.rr_parameters = nullptr;
  }
  ngx.rr_available = false;
  ngx.rr_extensions_enabled = false;
#endif
  if (ngx.initialized) {
    ngx_ok(NVSDK_NGX_VULKAN_Shutdown1(device.vk_handle()), "shutdown");
  }
  ngx.device = nullptr;
  ngx.initialized = false;
  ngx.available = false;
  ngx.sr_extensions_enabled = false;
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
    case DLSSQuality::DLAA:
      return NVSDK_NGX_PerfQuality_Value_DLAA;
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
  if (ngx.device == nullptr) {
    return false;
  }
  initialize_locked();
  return ngx.available;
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

#ifdef WITH_NVIDIA_NGX_RR

bool dlss_rr_supported()
{
  if (active_vk_context() == nullptr) {
    return false;
  }
  std::scoped_lock lock(ngx.mutex);
  if (ngx.device == nullptr || !ngx.rr_extensions_enabled) {
    return false;
  }
  initialize_locked();
  return ngx.rr_available;
}

bool dlss_rr_optimal_size(int2 output_extent, DLSSQuality quality, int2 &render_extent)
{
  if (output_extent.x <= 0 || output_extent.y <= 0 || !dlss_rr_supported()) {
    return false;
  }
  std::scoped_lock lock(ngx.mutex);
  NVSDK_NGX_Parameter *parameters = ngx.rr_parameters;
  void *callback = nullptr;
  /* The SDK exposes the RR settings helper only in the D3D/CUDA headers. Use the same
   * backend-independent capability callback with the Vulkan parameter object. */
  if (!ngx_ok(NVSDK_NGX_Parameter_GetVoidPointer(
                  parameters, NVSDK_NGX_Parameter_DLSSDOptimalSettingsCallback, &callback),
              "RR optimal settings callback query") ||
      callback == nullptr)
  {
    return false;
  }
  NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_Width, uint(output_extent.x));
  NVSDK_NGX_Parameter_SetUI(parameters, NVSDK_NGX_Parameter_Height, uint(output_extent.y));
  NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_PerfQualityValue, ngx_quality(quality));
  NVSDK_NGX_Parameter_SetI(parameters, NVSDK_NGX_Parameter_RTXValue, false);
  const auto get_optimal_settings = reinterpret_cast<PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback>(
      callback);
  unsigned int w = 0, h = 0;
  if (!ngx_ok(get_optimal_settings(parameters), "RR optimal size query") ||
      !ngx_ok(NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_OutWidth, &w),
              "RR optimal width query") ||
      !ngx_ok(NVSDK_NGX_Parameter_GetUI(parameters, NVSDK_NGX_Parameter_OutHeight, &h),
              "RR optimal height query") ||
      w == 0 || h == 0 || w > uint(output_extent.x) || h > uint(output_extent.y))
  {
    return false;
  }
  render_extent = int2(int(w), int(h));
  return true;
}

#endif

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

#ifdef WITH_NVIDIA_NGX_RR

DLSSFeature *dlss_rr_feature_create(int2 render_extent, int2 output_extent, DLSSQuality quality)
{
  VKContext *context = active_vk_context();
  if (context == nullptr || render_extent.x <= 0 || render_extent.y <= 0 ||
      output_extent.x < render_extent.x || output_extent.y < render_extent.y ||
      !dlss_rr_supported())
  {
    return nullptr;
  }

  struct Creation {
    NVSDK_NGX_DLSSD_Create_Params parameters{};
    NVSDK_NGX_Handle *handle = nullptr;
    bool succeeded = false;
  } creation;
  creation.parameters.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
  creation.parameters.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
  creation.parameters.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_Linear;
  creation.parameters.InWidth = uint(render_extent.x);
  creation.parameters.InHeight = uint(render_extent.y);
  creation.parameters.InTargetWidth = uint(output_extent.x);
  creation.parameters.InTargetHeight = uint(output_extent.y);
  creation.parameters.InPerfQualityValue = ngx_quality(quality);
  creation.parameters.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
                                             NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                             NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
  const TimelineValue timeline = submit_native(
      *context,
      [](VkCommandBuffer commands, void *data) {
        Creation &creation = *static_cast<Creation *>(data);
        std::scoped_lock lock(ngx.mutex);
        creation.succeeded = ngx_ok(NGX_VULKAN_CREATE_DLSSD_EXT1(ngx.device->vk_handle(),
                                                                 commands,
                                                                 1,
                                                                 1,
                                                                 &creation.handle,
                                                                 ngx.rr_parameters,
                                                                 &creation.parameters),
                                     "Ray Reconstruction feature creation");
      },
      &creation);
  ngx.device->wait_for_timeline(timeline);
  if (!creation.succeeded || creation.handle == nullptr) {
    return nullptr;
  }
  DLSSFeature *feature = new DLSSFeature{creation.handle, render_extent, output_extent, timeline, true};
  std::scoped_lock lock(ngx.mutex);
  ngx.features.add(feature);
  return feature;
}

#endif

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

static void end_rendering(VKContext &context)
{
  if (context.has_active_framebuffer()) {
    VKFrameBuffer &framebuffer = *context.active_framebuffer_get();
    if (framebuffer.is_rendering()) {
      framebuffer.rendering_end(context);
    }
  }
}

static NVSDK_NGX_Resource_VK ngx_image_resource(
    VKContext &context, VKTexture &texture, bool output, bool general_layout = false)
{
  const VkImageAspectFlags aspect = to_vk_image_aspect_flag_bits(texture.device_format_get());
  const VkImage image = texture.vk_image_handle();
  const VKImageViewFlags flags = VKImageViewFlags::NO_SWIZZLING |
                                 (output ? VKImageViewFlags::FOR_STORAGE_IMAGE :
                                           VKImageViewFlags::DEFAULT);
  const VKImageView &view = texture.image_view_get(VKImageViewArrayed::NOT_ARRAYED, flags);
  /* The graph owns the image references and tracks NGX reads/writes across submissions. */
  context.render_graph().add_node(render_graph::VKSynchronizationCreateInfo{
      image,
      output || general_layout ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      aspect,
      VkAccessFlags(output ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT)});
  return NVSDK_NGX_Create_ImageView_Resource_VK(view.vk_handle(),
                                               image,
                                               {aspect, 0, 1, 0, 1},
                                               view.vk_format(),
                                               texture.width_get(),
                                               texture.height_get(),
                                               output);
}

bool dlss_evaluate(DLSSFeature *feature, const DLSSFrame &frame)
{
  VKContext *context = active_vk_context();
  if (context == nullptr || feature == nullptr || feature->handle == nullptr ||
      feature->ray_reconstruction || !std::isfinite(frame.jitter.x) || !std::isfinite(frame.jitter.y))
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

  end_rendering(*context);

  struct Evaluation {
    NVSDK_NGX_Handle *handle;
    NVSDK_NGX_VK_DLSS_Eval_Params parameters{};
    bool succeeded = false;
  } evaluation{feature->handle};
  std::array<NVSDK_NGX_Resource_VK, 4> resources;
  for (int i = 0; i < int(textures.size()); i++) {
    resources[i] = ngx_image_resource(*context, *textures[i], i == 3);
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

#ifdef WITH_NVIDIA_NGX_RR

/* Blender stores matrices for column vectors. Those bytes are in row-major order for the
 * transposed matrices used with the RR SDK's row vectors. */
static bool copy_rr_matrix(const float4x4 &matrix, std::array<float, 16> &values)
{
  for (int col = 0; col < 4; col++) {
    for (int row = 0; row < 4; row++) {
      const float value = matrix[col][row];
      if (!std::isfinite(value)) {
        return false;
      }
      values[4 * col + row] = value;
    }
  }
  return true;
}

bool dlss_rr_evaluate(DLSSFeature *feature, const DLSSRRFrame &rr_frame)
{
  VKContext *context = active_vk_context();
  const DLSSFrame &frame = rr_frame.frame;
  if (context == nullptr || feature == nullptr || feature->handle == nullptr ||
      !feature->ray_reconstruction || !std::isfinite(frame.jitter.x) ||
      !std::isfinite(frame.jitter.y))
  {
    return false;
  }

  const int2 extent = feature->render_extent;
  VKTexture *color = validate_texture(frame.color, extent, false);
  VKTexture *depth = validate_texture(frame.depth, extent, false);
  VKTexture *motion = validate_texture(frame.motion_vectors, extent, false);
  VKTexture *output = validate_texture(frame.output, feature->output_extent, true);
  VKTexture *normal_roughness = validate_texture(rr_frame.normal_roughness, extent, false);
  VKTexture *diffuse = validate_texture(rr_frame.diffuse_albedo, extent, false);
  VKTexture *specular = validate_texture(rr_frame.specular_albedo, extent, false);
  VKTexture *reflection_motion = rr_frame.specular_motion_vectors == nullptr ?
                                     motion :
                                     validate_texture(rr_frame.specular_motion_vectors, extent, false);
  const auto valid_rgba = [output](const VKTexture *input) {
    return input != nullptr && input != output &&
           input->device_format_get() == TextureFormat::SFLOAT_16_16_16_16;
  };
  if (!valid_rgba(color) || !valid_rgba(normal_roughness) || !valid_rgba(diffuse) ||
      !valid_rgba(specular) || output == nullptr ||
      output->device_format_get() != TextureFormat::SFLOAT_16_16_16_16 || depth == nullptr ||
      (depth->device_format_get() != TextureFormat::SFLOAT_32 &&
       depth->device_format_get() != TextureFormat::SFLOAT_32_DEPTH) ||
      motion == nullptr || motion->device_format_get() != TextureFormat::SFLOAT_16_16 ||
      reflection_motion == nullptr ||
      reflection_motion->device_format_get() != TextureFormat::SFLOAT_16_16)
  {
    CLOG_WARN(&LOG, "Invalid input or output textures for NGX Ray Reconstruction");
    return false;
  }

  std::array<float, 16> world_to_view, view_to_clip;
  if (!copy_rr_matrix(rr_frame.world_to_view, world_to_view) ||
      !copy_rr_matrix(rr_frame.view_to_clip, view_to_clip))
  {
    return false;
  }

  end_rendering(*context);
  NVSDK_NGX_Resource_VK color_resource = ngx_image_resource(*context, *color, false, true);
  NVSDK_NGX_Resource_VK depth_resource = ngx_image_resource(*context, *depth, false, true);
  NVSDK_NGX_Resource_VK motion_resource = ngx_image_resource(*context, *motion, false, true);
  NVSDK_NGX_Resource_VK output_resource = ngx_image_resource(*context, *output, true);
  NVSDK_NGX_Resource_VK normal_resource = ngx_image_resource(*context, *normal_roughness, false, true);
  NVSDK_NGX_Resource_VK diffuse_resource = ngx_image_resource(*context, *diffuse, false, true);
  NVSDK_NGX_Resource_VK specular_resource = ngx_image_resource(*context, *specular, false, true);
  NVSDK_NGX_Resource_VK reflection_motion_resource = reflection_motion == motion ?
                                                         motion_resource :
                                                         ngx_image_resource(
                                                             *context, *reflection_motion, false, true);

  struct Evaluation {
    NVSDK_NGX_Handle *handle;
    NVSDK_NGX_VK_DLSSD_Eval_Params parameters{};
    bool succeeded = false;
  } evaluation{feature->handle};
  evaluation.parameters.pInColor = &color_resource;
  evaluation.parameters.pInDepth = &depth_resource;
  evaluation.parameters.pInMotionVectors = &motion_resource;
  evaluation.parameters.pInOutput = &output_resource;
  evaluation.parameters.pInNormals = &normal_resource;
  evaluation.parameters.pInRoughness = &normal_resource;
  evaluation.parameters.pInDiffuseAlbedo = &diffuse_resource;
  evaluation.parameters.pInSpecularAlbedo = &specular_resource;
  evaluation.parameters.pInMotionVectorsReflections = &reflection_motion_resource;
  evaluation.parameters.pInWorldToViewMatrix = world_to_view.data();
  evaluation.parameters.pInViewToClipMatrix = view_to_clip.data();
  evaluation.parameters.InJitterOffsetX = frame.jitter.x;
  evaluation.parameters.InJitterOffsetY = frame.jitter.y;
  evaluation.parameters.InRenderSubrectDimensions = {uint(extent.x), uint(extent.y)};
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
        evaluation.succeeded = ngx_ok(NGX_VULKAN_EVALUATE_DLSSD_EXT(
                                          commands, evaluation.handle, ngx.rr_parameters,
                                          &evaluation.parameters),
                                      "Ray Reconstruction evaluation");
      },
      &evaluation);
  return evaluation.succeeded;
}

#endif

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

#ifndef WITH_NVIDIA_NGX_RR

bool dlss_rr_supported()
{
  return false;
}

bool dlss_rr_optimal_size(int2 /*output_extent*/, DLSSQuality /*quality*/, int2 & /*render_extent*/)
{
  return false;
}

DLSSFeature *dlss_rr_feature_create(int2 /*render_extent*/,
                                    int2 /*output_extent*/,
                                    DLSSQuality /*quality*/)
{
  return nullptr;
}

bool dlss_rr_evaluate(DLSSFeature * /*feature*/, const DLSSRRFrame & /*frame*/)
{
  return false;
}

#endif

}  // namespace blender::gpu
