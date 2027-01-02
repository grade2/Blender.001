/* SPDX-FileCopyrightText: 2027 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "DEG_depsgraph_query.hh"

#include "eevee_instance.hh"
#include "eevee_pipeline.hh"

namespace blender::eevee {

gpu::TextureFormat screen_buffer_format(int format)
{
  using Format = gpu::TextureFormat;
  static constexpr Format formats[] = {Format::SFLOAT_16,
                                       Format::SFLOAT_16_16,
                                       Format::SFLOAT_16_16_16_16,
                                       Format::SFLOAT_32,
                                       Format::SFLOAT_32_32,
                                       Format::SFLOAT_32_32_32_32};
  return formats[format];
}

void ScreenBufferTarget::prepare(Instance &inst,
                                 const unsigned int owner_uid,
                                 const GPUScreenBuffer &settings,
                                 const int2 extent,
                                 int4 &valid,
                                 const bool camera_view)
{
  input = inst.pipelines.screen_buffer_fallback();
  previous = input;
  pending = nullptr;
  const int slot = settings.history_slot;
  if (slot < 0 || !camera_view || !inst.screen_history) {
    return;
  }
  gpu::Texture *last = nullptr;
  pending = inst.screen_history->acquire(owner_uid,
                                         inst.screen_history_face,
                                         settings.history_name,
                                         extent,
                                         settings.divisor,
                                         screen_buffer_format(settings.format),
                                         last);
  if (last && slot < 128) {
    previous = last;
    valid[slot / 32] |= int(1u << (slot % 32));
  }
}

gpu::Texture *ScreenBufferTarget::acquire(const GPUScreenBuffer &settings, const int2 size)
{
  if (pending) {
    return pending;
  }
  transient.acquire_2d(size,
                       screen_buffer_format(settings.format),
                       GPU_TEXTURE_USAGE_ATTACHMENT | GPU_TEXTURE_USAGE_SHADER_READ);
  return transient;
}

void ScreenBufferTarget::release()
{
  transient.release();
  pending = previous = input = nullptr;
}

gpu::Texture *ForwardPipeline::screen_buffer_depth(View &view, TextureFromPool &copy, int2 extent)
{
  RenderBuffers &buffers = inst_.render_buffers;
  if (!has_opaque_) {
    return buffers.depth_tx;
  }

  /* The forward prepass runs after deferred shading. Include its opaque occluders in local
   * neighborhood reads without changing scene depth, motion vectors or raycast visibility. */
  constexpr eGPUTextureUsage usage = GPU_TEXTURE_USAGE_ATTACHMENT | GPU_TEXTURE_USAGE_SHADER_READ;
  copy.acquire_2d(extent, RenderBuffers::depth_format, usage);
  GPU_texture_copy(copy, buffers.depth_tx);
  TextureFromPool velocity("Material.ScreenBuffer.Velocity");
  velocity.acquire_2d(extent, buffers.vector_tx_format(), usage);
  Framebuffer private_fb("Material.ScreenBuffer.Prepass");
  private_fb.ensure(GPU_ATTACHMENT_TEXTURE(copy),
                    GPU_ATTACHMENT_NONE,
                    GPU_ATTACHMENT_NONE,
                    GPU_ATTACHMENT_TEXTURE(velocity));
  gpu::FrameBuffer *target = GPU_framebuffer_active_get();
  private_fb.bind();
  prepass_.render(view, private_fb, nullptr, true);
  GPU_framebuffer_bind(target);
  return copy;
}

PassMain::Sub *MaterialScreenBuffers::add(Instance &inst,
                                          blender::Material *material,
                                          GPUMaterial *gpumat,
                                          PassMain::Sub &surface,
                                          gpu::Texture **radiance_behind)
{
  auto bind_inputs = [&](PassMain::Sub &pass, Chain &chain) {
    pass.push_constant("material_pixel_size", &chain.pixel_size);
    pass.push_constant("material_history_valid", &chain.history_valid);
    for (GPUMaterialTexture &tex : GPU_material_textures(gpumat)) {
      if (!tex.is_screen_buffer) {
        continue;
      }
      const int i = tex.screen_buffer_index;
      if (i >= 0) {
        ScreenBufferTarget &target = chain.outputs[i];
        pass.bind_texture(tex.sampler_name,
                          tex.screen_buffer_previous ? &target.previous : &target.input,
                          GPUSamplerState{GPU_SAMPLER_FILTERING_LINEAR});
      }
      else {
        pass.bind_texture(tex.sampler_name, inst.pipelines.screen_buffer_fallback());
      }
    }
  };

  /* Shader bins can contain several materials, and motion variants can split one material
   * across several bins. Key the geometry and textures by the actual material, not the bin. */
  auto &chain = chains_.lookup_or_add_cb(gpumat, [&]() {
    auto data = std::make_unique<Chain>(int(GPU_material_screen_buffers(gpumat).size()));
    /* Evaluated copies can all have session UID zero, even for distinct materials. */
    data->material_uid = DEG_get_original(material)->id.session_uid;
    PassMain &pass = data->pass;
    pass.init();
    DRWState state = DRW_STATE_WRITE_COLOR | DRW_STATE_CLIP_CONTROL_UNIT_RANGE |
                     DRW_STATE_DEPTH_EQUAL;
    if (material->blend_flag & MA_BL_CULL_BACKFACE) {
      state |= DRW_STATE_CULL_BACK;
    }
    pass.state_set(state);
    pass.bind_texture(RBUFS_UTILITY_TEX_SLOT, inst.pipelines.utility_tx);
    pass.bind_resources(inst.uniform_data);
    pass.bind_resources(inst.sampling);
    pass.bind_resources(inst.hiz_buffer.front);
    const bool forward = radiance_behind == nullptr;
    if (forward) {
      pass.bind_resources(inst.volume.result);
    }
    else {
      /* The shared shader returns before writing the GBuffer, AOVs or Cryptomatte. Vulkan
       * nevertheless requires complete descriptors for the surface entry point. */
      inst.gbuffer.bind_optional_layers(pass);
      pass.bind_image(RBUFS_COLOR_SLOT, &inst.render_buffers.rp_color_tx);
      pass.bind_image(RBUFS_VALUE_SLOT, &inst.render_buffers.rp_value_tx);
      pass.bind_image(RBUFS_CRYPTOMATTE_SLOT, &inst.render_buffers.cryptomatte_tx);
      pass.bind_resources(inst.cryptomatte);
    }
    const bool lighting = forward || GPU_material_flag_get(gpumat, GPU_MATFLAG_SHADER_TO_RGBA) ||
                          GPU_material_flag_get(gpumat, GPU_MATFLAG_LIGHTING);
    if (lighting) {
      pass.bind_resources(inst.lights);
      pass.bind_resources(inst.shadows);
      pass.bind_resources(inst.planar_probes);
      pass.bind_texture(HIZ_PREVIOUS_LAYER_TEX_SLOT, &inst.hiz_buffer.back.ref_tx_);
      pass.bind_texture(RADIANCE_PREVIOUS_LAYER_TEX_SLOT,
                        forward ? &inst.render_buffers.combined_tx : radiance_behind);
    }
    if (lighting || GPU_material_flag_get(gpumat, GPU_MATFLAG_IBL)) {
      pass.bind_resources(inst.sphere_probes);
      pass.bind_resources(inst.volume_probes);
    }
    if (GPU_material_flag_get(gpumat, GPU_MATFLAG_RAYCAST)) {
      pass.bind_texture(RAYCAST_DEPTH_TEX_SLOT, &inst.render_buffers.raycast_depth_tx);
      pass.bind_texture(OBJECT_ID_TEX_SLOT, &inst.render_buffers.object_id_tx);
      pass.bind_texture(PREPASS_NORMAL_TEX_SLOT, &inst.render_buffers.prepass_normal_tx);
    }
    pass.material_set(*inst.manager, gpumat, true, inst.anisotropic_filtering);
    if (forward) {
      pass.push_constant("use_blended_screen_reflection", false);
    }
    pass.push_constant("material_screen_stage", &data->stage);
    bind_inputs(pass, *data);
    return data;
  });

  surface.push_constant("material_screen_stage", -1);
  bind_inputs(surface, *chain);
  return &chain->pass;
}

void MaterialScreenBuffers::render(Instance &inst, View &view, gpu::Texture *depth, int2 extent)
{
  if (chains_.is_empty()) {
    return;
  }
  gpu::FrameBuffer *target = GPU_framebuffer_active_get();
  gpu::Texture *dummy = inst.pipelines.screen_buffer_fallback();
  constexpr eGPUTextureUsage usage = GPU_TEXTURE_USAGE_ATTACHMENT | GPU_TEXTURE_USAGE_SHADER_READ;
  TextureFromPool full_size("Material.ScreenBuffer.FullSize");
  for (auto item : chains_.items()) {
    Chain &chain = *item.value;
    const Span<const GPUScreenBuffer> buffers = GPU_material_screen_buffers(item.key);
    chain.pixel_size = 1.0f / float2(extent);
    chain.history_valid = int4(0);
    /* History reads can reference a later stage, so bind every previous side first. */
    for (const int i : buffers.index_range()) {
      chain.outputs[i].prepare(inst, chain.material_uid, buffers[i], extent, chain.history_valid);
    }
    for (const int i : buffers.index_range()) {
      const GPUScreenBuffer &buffer = buffers[i];
      ScreenBufferTarget &output = chain.outputs[i];
      const gpu::TextureFormat format = screen_buffer_format(buffer.format);
      const int2 size = math::divide_ceil(extent, int2(buffer.divisor));
      gpu::Texture *result = output.acquire(buffer, size);
      gpu::Texture *attachment = result;
      if (buffer.divisor > 1) {
        full_size.acquire_2d(extent, format, usage);
        attachment = full_size;
      }
      framebuffer_.ensure(GPU_ATTACHMENT_TEXTURE(depth), GPU_ATTACHMENT_TEXTURE(attachment));
      framebuffer_.bind();
      framebuffer_.clear_color(float4(0.0f));
      chain.stage = i + 1;
      inst.manager->submit(chain.pass, view);
      GPU_framebuffer_bind(target);
      GPU_memory_barrier(GPU_BARRIER_TEXTURE_FETCH | GPU_BARRIER_FRAMEBUFFER);

      if (buffer.divisor > 1) {
        framebuffer_.ensure(GPU_ATTACHMENT_NONE, GPU_ATTACHMENT_TEXTURE(result));
        framebuffer_.bind();
        PassSimple resolve("Material.ScreenBuffer.Resolve");
        resolve.init();
        resolve.state_set(DRW_STATE_WRITE_COLOR | DRW_STATE_DEPTH_ALWAYS);
        resolve.shader_set(inst.shaders.static_shader_get(SCREEN_BUFFER_RESOLVE));
        resolve.bind_texture("source_tx", full_size);
        resolve.push_constant("divisor", buffer.divisor);
        resolve.draw_procedural(GPU_PRIM_TRIS, 1, 3);
        inst.manager->submit(resolve);
        GPU_framebuffer_bind(target);
        GPU_memory_barrier(GPU_BARRIER_TEXTURE_FETCH | GPU_BARRIER_FRAMEBUFFER);
        full_size.release();
      }

      /* Publish only after detaching the writer. Never sample a current or expired target. */
      output.input = result;
      for (const int j : IndexRange(i)) {
        if (buffers[j].last_use == i) {
          chain.outputs[j].input = dummy;
          chain.outputs[j].transient.release();
        }
      }
    }
  }
}

void MaterialScreenBuffers::release()
{
  for (auto &chain : chains_.values()) {
    for (ScreenBufferTarget &output : chain->outputs) {
      output.release();
    }
  }
}

}  // namespace blender::eevee
