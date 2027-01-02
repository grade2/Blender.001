/* SPDX-FileCopyrightText: 2027 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "RE_eevee_screen_buffer.hh"

#include "BLI_math_vector.hh"
#include "GPU_texture.hh"

namespace blender::eevee {

ScreenBufferHistory::Pair::~Pair()
{
  GPU_TEXTURE_FREE_SAFE(previous);
  GPU_TEXTURE_FREE_SAFE(current);
}

bool ScreenBufferHistory::begin_frame(const int frame,
                                      const unsigned int scene_uid,
                                      const char *layer)
{
  const bool redraw = !pairs_.empty() &&
                      (frame != frame_ || scene_uid != scene_uid_ || layer_ != layer);
  if (scene_uid != scene_uid_ || layer_ != layer ||
      (frame != frame_ && int64_t(frame) != int64_t(frame_) + 1))
  {
    pairs_.clear();
  }
  else if (frame != frame_) {
    /* An absent material or disabled writer cannot contribute an older frame. */
    std::erase_if(pairs_, [](const auto &item) { return !item.second.written; });
    for (auto &[key, pair] : pairs_) {
      std::swap(pair.previous, pair.current);
      pair.written = false;
    }
  }
  frame_ = frame;
  scene_uid_ = scene_uid;
  layer_ = layer;
  return redraw;
}

void ScreenBufferHistory::begin_sample()
{
  /* Repeated TAA samples and viewport redraws replace only the pending side. */
  for (auto &[key, pair] : pairs_) {
    pair.written = false;
  }
}

void ScreenBufferHistory::discard()
{
  pairs_.clear();
}

gpu::Texture *ScreenBufferHistory::acquire(const unsigned int owner_uid,
                                           const int face,
                                           const std::string &name,
                                           const int2 extent,
                                           const int divisor,
                                           const gpu::TextureFormat format,
                                           gpu::Texture *&r_previous)
{
  Pair &pair = pairs_[{owner_uid, face, name}];
  /* Compare the full extent too: two odd sizes can have identical reduced dimensions. */
  if (pair.extent != extent || pair.divisor != divisor ||
      (pair.previous && GPU_texture_format(pair.previous) != format) ||
      (pair.current && GPU_texture_format(pair.current) != format))
  {
    GPU_TEXTURE_FREE_SAFE(pair.previous);
    GPU_TEXTURE_FREE_SAFE(pair.current);
    pair.extent = extent;
    pair.divisor = divisor;
  }
  if (!pair.current) {
    const int2 size = math::divide_ceil(extent, int2(divisor));
    pair.current = GPU_texture_create_2d("EEVEE.ScreenHistory",
                                         size.x,
                                         size.y,
                                         1,
                                         format,
                                         GPU_TEXTURE_USAGE_ATTACHMENT |
                                             GPU_TEXTURE_USAGE_SHADER_READ,
                                         nullptr);
  }
  pair.written = true;
  r_previous = pair.previous;
  return pair.current;
}

}  // namespace blender::eevee
