/* SPDX-FileCopyrightText: 2027 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <tuple>

#include "BLI_math_vector_types.hh"

namespace blender {

struct RenderEngine;

namespace gpu {
class Texture;
enum class TextureFormat : uint8_t;
}  // namespace gpu

namespace eevee {

/** Per viewport or animation job/layer/view. Never shared between render jobs. */
class ScreenBufferHistory {
  /* World and material session UIDs are unique across ID types. Each panoramic face has
   * independent screen coordinates. Unlike shader indices, names survive reordering. */
  using Key = std::tuple<unsigned int, int, std::string>;
  struct Pair {
    gpu::Texture *previous = nullptr;
    gpu::Texture *current = nullptr;
    int2 extent = int2(0);
    int divisor = 0;
    bool written = false;

    Pair() = default;
    Pair(const Pair &) = delete;
    ~Pair();
  };
  std::map<Key, Pair> pairs_;
  int frame_ = 0;
  unsigned int scene_uid_ = 0;
  std::string layer_;

 public:
  /** Return true when a converged viewport must redraw because history changed. */
  bool begin_frame(int frame, unsigned int scene_uid, const char *layer);
  void begin_sample();
  void discard();

  /** Returns a persistent render target, and the immutable preceding frame if available. */
  gpu::Texture *acquire(unsigned int owner_uid,
                        int face,
                        const std::string &name,
                        int2 extent,
                        int divisor,
                        gpu::TextureFormat format,
                        gpu::Texture *&r_previous);
};

}  // namespace eevee

eevee::ScreenBufferHistory *RE_eevee_screen_buffer_history_get(RenderEngine *engine,
                                                               const char *layer_name,
                                                               const char *view_name);

}  // namespace blender
