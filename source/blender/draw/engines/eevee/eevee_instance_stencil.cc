/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "eevee_instance_stencil.hh"

#include "GPU_debug.hh"
#include "eevee_instance.hh"

namespace blender::eevee {

void InstanceStencil::sync()
{
  pass_.init();
  references_.clear();
  has_writers_ = has_overlays_ = has_layer_depth_ = false;
}

PassMain::Sub *InstanceStencil::add(Instance &inst,
                                    const Object *ob,
                                    const char *name,
                                    InstanceStencilSettings settings,
                                    bool back_faces_only,
                                    PassMain::Sub *&depth_pass)
{
  depth_pass = nullptr;
  if (references_.is_empty()) {
    PassMain::Sub &resources = pass_.sub("ResourceBind", -4.0f);
    resources.bind_texture(RBUFS_UTILITY_TEX_SLOT, inst.pipelines.utility_tx);
    resources.bind_resources(inst.uniform_data);
    resources.bind_resources(inst.lights);
    resources.bind_resources(inst.shadows);
    resources.bind_resources(inst.volume.result);
    resources.bind_resources(inst.sampling);
    resources.bind_resources(inst.hiz_buffer.front);
    resources.bind_resources(inst.volume_probes);
    resources.bind_resources(inst.sphere_probes);
    resources.bind_resources(inst.planar_probes);
  }

  /* Compress (root, user reference) to a nonzero private stencil value per sync. */
  const Object *root = nullptr;
  if (settings.isolate_root) {
    root = ob;
    while (root->parent != nullptr) {
      root = root->parent;
    }
  }
  const auto key = std::make_pair(root, settings.reference);
  const int64_t index = references_.index_of_or_add(key);
  if (index >= 255) {
    /* Never wrap onto another character or the unmarked background. */
    return nullptr;
  }

  const bool write = settings.mode == nodes::instance_stencil::Write;
  const bool occlude = settings.mode == nodes::instance_stencil::Occlude;
  has_writers_ |= write;
  has_overlays_ |= settings.mode == nodes::instance_stencil::Test;
  DRWState state = DRW_STATE_CLIP_CONTROL_UNIT_RANGE;
  if (back_faces_only) {
    state |= DRW_STATE_CULL_FRONT;
  }
  else if (settings.cull_back) {
    state |= DRW_STATE_CULL_BACK;
  }

  /* After visible masks are stamped, keep their stencil but reuse the private depth
   * attachment for the nearest eye/eyelid surface. All color queues run after this. */
  if (settings.nearest || occlude) {
    if (!has_layer_depth_) {
      pass_.sub("Reset Layer Depth", -2.0f).clear_depth(inst.film.depth.clear_value);
      has_layer_depth_ = true;
    }
    PassMain::Sub &layer = pass_.sub(name, -1.0f);
    layer.state_set(state | DRW_STATE_WRITE_DEPTH | inst.film.depth.test_state |
                    DRW_STATE_STENCIL_EQUAL);
    layer.state_stencil(0, uint8_t(index + 1), 0xff);
    if (occlude) {
      return &layer;
    }
    depth_pass = &layer;
  }
  PassMain::Sub &sub = pass_.sub(name, write ? -3.0f : float(settings.queue));
  if (write) {
    state |= DRW_STATE_DEPTH_EQUAL | DRW_STATE_WRITE_STENCIL | DRW_STATE_STENCIL_ALWAYS;
  }
  else {
    state |= DRW_STATE_WRITE_COLOR | DRW_STATE_BLEND_TRANSPARENCY | DRW_STATE_STENCIL_EQUAL;
    state |= settings.nearest ? DRW_STATE_DEPTH_EQUAL : DRW_STATE_DEPTH_ALWAYS;
  }
  sub.state_set(state);
  sub.state_stencil(write ? 0xff : 0, uint8_t(index + 1), 0xff);
  return &sub;
}

void InstanceStencil::render(Instance &inst,
                             View &view,
                             int2 extent,
                             gpu::Texture *depth,
                             Framebuffer &original,
                             gpu::Texture *red,
                             gpu::Texture *green,
                             gpu::Texture *blue,
                             gpu::Texture *alpha)
{
  if (!has_writers_ || !has_overlays_) {
    return;
  }

  GPU_debug_group_begin("Forward.PrivateStencil");
  TextureFromPool private_depth("InstanceStencil.Depth");
  private_depth.acquire_2d(
      extent, RenderBuffers::depth_format, GPU_TEXTURE_USAGE_ATTACHMENT | GPU_TEXTURE_USAGE_SHADER_READ);
  GPU_texture_copy(private_depth, depth);
  /* Match the forward color layout; never clear the accumulated opaque color or scene depth. */
  if (green) {
    framebuffer_.ensure(GPU_ATTACHMENT_TEXTURE(private_depth),
                        GPU_ATTACHMENT_TEXTURE(red),
                        GPU_ATTACHMENT_TEXTURE(green),
                        GPU_ATTACHMENT_TEXTURE(blue),
                        GPU_ATTACHMENT_TEXTURE(alpha));
  }
  else {
    framebuffer_.ensure(GPU_ATTACHMENT_TEXTURE(private_depth), GPU_ATTACHMENT_TEXTURE(red));
  }
  framebuffer_.bind();
  GPU_framebuffer_clear_stencil(framebuffer_, 0);
  inst.manager->submit(pass_, view);
  original.bind();
  private_depth.release();
  GPU_debug_group_end();
}

}  // namespace blender::eevee
