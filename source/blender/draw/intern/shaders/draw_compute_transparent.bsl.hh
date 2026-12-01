/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "draw_shader_shared.hh"

namespace draw {
struct ComputeTransparentSort {
  [[storage(0, read)]] ObjectMatrices (&matrix_buf)[];
  [[storage(1, read)]] ObjectBounds (&bounds_buf)[];
  [[storage(2, read)]] uint (&candidate_ids)[];
  [[storage(3, write)]] uint (&ranked_ids)[];
  [[push_constant]] int candidate_count;
  [[push_constant]] float4x4 view_matrix;
};
[[compute, local_size(64)]] void compute_transparent_sort_main(
    [[resource_table]] ComputeTransparentSort &srt, [[global_invocation_id]] const uint3 global_id)
{
  uint i = global_id.x;
  if (i >= uint(srt.candidate_count)) {
    return;
  }
  uint id = srt.candidate_ids[i];
  if (srt.bounds_buf[id].bounding_sphere.w == -3.0f) {
    return;
  }
  float depth = (srt.view_matrix * float4(srt.matrix_buf[id].model[3].xyz, 1.0f)).z;
  uint rank = 0u;
  for (uint j = 0u; j < uint(srt.candidate_count); j++) {
    uint other = srt.candidate_ids[j];
    if (srt.bounds_buf[other].bounding_sphere.w == -3.0f) {
      continue;
    }
    float other_depth = (srt.view_matrix * float4(srt.matrix_buf[other].model[3].xyz, 1.0f)).z;
    if (other_depth < depth || (other_depth == depth && other < id)) {
      rank++;
    }
  }
  srt.ranked_ids[rank] = id;
}
PipelineCompute compute_transparent_sort(compute_transparent_sort_main);

struct ComputeTransparentMask {
  [[storage(0, read)]] uint (&source_visibility)[];
  [[storage(1, read)]] uint (&ranked_ids)[];
  [[storage(2, write)]] uint (&rank_visibility)[];
  [[push_constant]] int rank_index;
  [[push_constant]] int word_count;
  [[push_constant]] int visibility_word_per_draw;
};
[[compute, local_size(64)]] void compute_transparent_mask_main(
    [[resource_table]] ComputeTransparentMask &srt, [[global_invocation_id]] const uint3 global_id)
{
  uint word = global_id.x;
  if (word >= uint(srt.word_count)) {
    return;
  }
  uint id = srt.ranked_ids[srt.rank_index];
  uint visible = 0u;
  if (id != 0xFFFFFFFFu) {
    if (srt.visibility_word_per_draw == 0) {
      if (word == id / 32u) {
        visible = srt.source_visibility[word] & (1u << (id % 32u));
      }
    }
    else if (word / uint(srt.visibility_word_per_draw) == id) {
      visible = srt.source_visibility[word];
    }
  }
  srt.rank_visibility[word] = visible;
}
PipelineCompute compute_transparent_mask(compute_transparent_mask_main);
}  // namespace draw
