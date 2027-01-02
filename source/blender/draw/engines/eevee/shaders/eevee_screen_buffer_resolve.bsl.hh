/* SPDX-FileCopyrightText: 2027 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_fullscreen.bsl.hh"

namespace eevee::screen_buffer {

struct Resolve {
  [[sampler(0)]] sampler2D source_tx;
  [[push_constant]] int divisor;
};

struct FragOut {
  [[frag_color(0)]] float4 value;
};

[[vertex]]
void resolve_vert([[vertex_id]] const int vert_id, [[position]] float4 &out_position)
{
  fullscreen_vertex(vert_id, out_position);
}

/* A texel owns exactly the source centers which address it with normalized nearest sampling.
 * First center = ceil(texel * src / dst - 0.5). Use integers to keep boundary ties stable. */
int2 block_start(int2 texel, int2 src, int2 dst)
{
  return (2 * texel * src + dst - int2(1)) / (2 * dst);
}

/* Rasterize against the original prepass depth. Uncovered samples contribute zero. */
[[fragment]]
void resolve_frag([[resource_table]] const Resolve &srt,
                  [[frag_coord]] const float4 frag_co,
                  [[out]] FragOut &frag_out)
{
  int2 src = textureSize(srt.source_tx, 0);
  int2 dst = (src + int2(srt.divisor - 1)) / srt.divisor;
  int2 start = block_start(int2(frag_co.xy), src, dst);
  int2 end = block_start(int2(frag_co.xy) + int2(1), src, dst);
  float4 sum = float4(0.0f);
  for (int y = start.y; y < end.y; y++) {
    for (int x = start.x; x < end.x; x++) {
      sum += texelFetch(srt.source_tx, int2(x, y), 0);
    }
  }
  int2 count = end - start;
  frag_out.value = sum / float(count.x * count.y);
}

}  // namespace eevee::screen_buffer

PipelineGraphic eevee_screen_buffer_resolve(eevee::screen_buffer::resolve_vert,
                                            eevee::screen_buffer::resolve_frag);
