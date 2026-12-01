/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "../tests/draw_testing.hh"
#include "BLI_math_matrix.hh"
#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "GPU_uniform_buffer.hh"
#include "draw_compute.hh"
#include "draw_defines.hh"
#include "draw_resource.hh"
#include "testing/testing.h"

namespace blender::draw {

/* This uses the actual scatter shader and Manager buffer layout, not a separate mock
 * transform path. Readback is test-only; production visibility consumes these buffers on GPU. */
static void test_compute_manager_resource_scatter()
{
  constexpr int capacity = 4;
  Vector<compute::Instance> records(3);
  records[0] = {};
  records[0].transform = math::from_location<float4x4>(float3(2.0f, 0.0f, 0.0f));
  records[0].identity = uint4(7, 0, 0, 0);
  records[0].geometry = uint4(0);
  records[1] = records[0];
  records[1].transform[0].x = -2.0f;
  records[1].transform[1].y = 3.0f;
  records[1].identity.x = 8;
  records[2] = records[0];
  records[2].geometry.x = 1;
  ComputeStreamHeader header{0, 3, 3, 0};
  Vector<ObjectMatrices> matrices(1 + capacity * 4);
  Vector<ObjectBounds> bounds(matrices.size());
  Vector<ObjectInfos> infos(matrices.size());
  matrices[0].sync(float4x4::identity());
  infos[0].sync();
  infos[0].ob_color = float4(0.2f, 0.4f, 0.6f, 1.0f);
  infos[0].light_and_shadow_set_membership = 0x1234;
  infos[0].object_attrs_offset = 12;
  infos[0].object_attrs_len = 3;
  for (ObjectBounds &bound : bounds) {
    bound = {};
    bound.bounding_sphere.w = -3.0f;
  }
  gpu::StorageBuf *record_buf = GPU_storagebuf_create_ex(
      records.as_span().size_in_bytes(), records.data(), GPU_USAGE_DYNAMIC, "scatter_records");
  gpu::StorageBuf *header_buf = GPU_storagebuf_create_ex(
      sizeof(header), &header, GPU_USAGE_DYNAMIC, "scatter_headers");
  gpu::StorageBuf *matrix_buf = GPU_storagebuf_create_ex(
      matrices.as_span().size_in_bytes(), matrices.data(), GPU_USAGE_DYNAMIC, "scatter_matrices");
  gpu::StorageBuf *bounds_buf = GPU_storagebuf_create_ex(
      bounds.as_span().size_in_bytes(), bounds.data(), GPU_USAGE_DYNAMIC, "scatter_bounds");
  gpu::StorageBuf *infos_buf = GPU_storagebuf_create_ex(
      infos.as_span().size_in_bytes(), infos.data(), GPU_USAGE_DYNAMIC, "scatter_infos");
  gpu::Shader *shader = GPU_shader_create_from_info_name("draw_compute_resources");
  ASSERT_NE(shader, nullptr);
  GPU_shader_bind(shader);
  GPU_storagebuf_bind(record_buf, GPU_shader_get_ssbo_binding(shader, "compute_records"));
  GPU_storagebuf_bind(header_buf, GPU_shader_get_ssbo_binding(shader, "compute_headers"));
  GPU_storagebuf_bind(matrix_buf, GPU_shader_get_ssbo_binding(shader, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf, GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
  GPU_storagebuf_bind(infos_buf, GPU_shader_get_ssbo_binding(shader, "infos_buf"));
  GPU_shader_uniform_1i(shader, "output_stream", 0);
  GPU_shader_uniform_1i(shader, "resource_capacity", capacity);
  GPU_shader_uniform_1f(shader, "normal_offset", 0.1f);
  const float3 local_min(-1.0f, -2.0f, -3.0f), local_max(1.0f, 2.0f, 3.0f);
  GPU_shader_uniform_3fv(shader, "bounds_min", local_min);
  GPU_shader_uniform_3fv(shader, "bounds_max", local_max);
  for (int g = 0; g < 2; g++) {
    for (int sign = 0; sign < 2; sign++) {
      GPU_shader_uniform_1i(shader, "geometry_id", g);
      GPU_shader_uniform_1i(shader, "negative", sign);
      GPU_shader_uniform_1i(shader, "resource_start", 1 + (g * 2 + sign) * capacity);
      GPU_compute_dispatch(shader, 1, 1, 1);
      GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
    }
  }
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(matrix_buf, matrices.data());
  GPU_storagebuf_read(bounds_buf, bounds.data());
  GPU_storagebuf_read(infos_buf, infos.data());
  for (int bucket = 0; bucket < 4; bucket++) {
    const int start = 1 + bucket * capacity;
    EXPECT_EQ(bounds[start].bounding_sphere.w, bucket == 3 ? -3.0f : 0.0f);
    for (int slot = 1; slot < capacity; slot++) {
      EXPECT_EQ(bounds[start + slot].bounding_sphere.w, -3.0f);
      EXPECT_FALSE(drw_bounds_corners_are_valid(bounds[start + slot]));
    }
  }
  EXPECT_EQ(matrices[1].model[3].x, 2.0f);
  EXPECT_EQ(matrices[1 + capacity].model[0].x, -2.0f);
  EXPECT_NEAR(matrices[1 + capacity].model_inverse[0].x, -0.5f, 1e-6f);
  EXPECT_NE(uint(infos[1 + capacity].flag) & uint(OBJECT_NEGATIVE_SCALE), 0u);
  EXPECT_EQ(uint(infos[1].flag) & uint(OBJECT_NEGATIVE_SCALE), 0u);
  EXPECT_EQ(infos[1].object_attrs_offset, 12u);
  EXPECT_EQ(infos[1].object_attrs_len, 3u);
  EXPECT_EQ(infos[1].light_and_shadow_set_membership, 0x1234u);
  EXPECT_NEAR(infos[1 + capacity].shadow_terminator_normal_offset, 0.3f, 1e-6f);
  EXPECT_EQ(float3(bounds[1].bounding_corners[0]), local_min);
  gpu::Shader *finalize = GPU_shader_create_from_info_name("draw_resource_finalize");
  ASSERT_NE(finalize, nullptr);
  GPU_shader_bind(finalize);
  GPU_shader_uniform_1i(finalize, "resource_len", matrices.size());
  GPU_storagebuf_bind(matrix_buf, GPU_shader_get_ssbo_binding(finalize, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf, GPU_shader_get_ssbo_binding(finalize, "bounds_buf"));
  GPU_storagebuf_bind(infos_buf, GPU_shader_get_ssbo_binding(finalize, "infos_buf"));
  GPU_compute_dispatch(finalize, 1, 1, 1);
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(bounds_buf, bounds.data());
  EXPECT_GT(bounds[1].bounding_sphere.w, 0.0f);
  EXPECT_EQ(bounds[1].bounding_sphere.x, 2.0f);
  for (int bucket = 0; bucket < 4; bucket++) {
    for (int slot = bucket == 3 ? 0 : 1; slot < capacity; slot++) {
      EXPECT_EQ(bounds[1 + bucket * capacity + slot].bounding_sphere.w, -3.0f);
    }
  }
  GPU_shader_free(finalize);
  GPU_shader_free(shader);
  GPU_storagebuf_free(record_buf);
  GPU_storagebuf_free(header_buf);
  GPU_storagebuf_free(matrix_buf);
  GPU_storagebuf_free(bounds_buf);
  GPU_storagebuf_free(infos_buf);
}
DRAW_TEST(compute_manager_resource_scatter)

static void test_compute_disabled_resource_multiview_visibility()
{
  ObjectBounds bounds[2]{};
  bounds[0].bounding_sphere.w = -1.0f; /* Existing bypass-culling resource. */
  bounds[1].bounding_sphere.w = -3.0f; /* Unused generated capacity. */
  ViewCullingData culling[64]{};
  for (ViewCullingData &view : culling) {
    view.bound_sphere.w = 1.0f;
  }
  gpu::StorageBuf *bounds_buf = GPU_storagebuf_create_ex(
      sizeof(bounds), bounds, GPU_USAGE_DYNAMIC, "compute_visibility_bounds");
  gpu::UniformBuf *culling_buf = GPU_uniformbuf_create_ex(
      sizeof(culling), culling, "compute_visibility_views");
  gpu::StorageBuf *visibility = GPU_storagebuf_create_ex(
      4 * sizeof(uint), nullptr, GPU_USAGE_DYNAMIC, "compute_visibility_mask");
  for (const bool no_culling : {false, true}) {
    gpu::Shader *shader = GPU_shader_create_from_info_name(
        no_culling ? "draw_compute_disabled_visibility" : "draw_visibility_compute");
    ASSERT_NE(shader, nullptr);
    GPU_shader_bind(shader);
    GPU_storagebuf_bind(bounds_buf, GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
    GPU_storagebuf_bind(visibility, GPU_shader_get_ssbo_binding(shader, "visibility_buf"));
    GPU_uniformbuf_bind(culling_buf, DRW_VIEW_CULLING_UBO_SLOT);
    GPU_shader_uniform_1i(shader, "resource_len", 2);
    for (int views : {1, 64}) {
      GPU_storagebuf_clear(visibility, 0xFFFFFFFFu);
      if (!no_culling) {
        GPU_shader_uniform_1i(shader, "view_len", views);
      }
      GPU_shader_uniform_1i(shader, "visibility_word_per_draw", views == 1 ? 0 : 2);
      GPU_compute_dispatch(shader, 1, 1, 1);
      GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
      uint mask[4];
      GPU_storagebuf_read(visibility, mask);
      if (views == 1) {
        EXPECT_EQ(mask[0] & 3u, 1u);
      }
      else {
        EXPECT_EQ(mask[0], 0xFFFFFFFFu);
        EXPECT_EQ(mask[1], 0xFFFFFFFFu);
        EXPECT_EQ(mask[2], 0u);
        EXPECT_EQ(mask[3], 0u);
      }
    }
    GPU_shader_free(shader);
  }
  GPU_storagebuf_free(bounds_buf);
  GPU_storagebuf_free(visibility);
  GPU_uniformbuf_free(culling_buf);
}
DRAW_TEST(compute_disabled_resource_multiview_visibility)

static void test_compute_transparent_global_rank()
{
  ObjectMatrices matrices[5];
  ObjectBounds bounds[5]{};
  for (int i = 0; i < 5; i++) {
    matrices[i].sync(float4x4::identity());
    bounds[i].bounding_sphere.w = 1.0f;
  }
  matrices[1].model[3].z = -1.0f;
  matrices[2].model[3].z = -4.0f;
  matrices[3].model[3].z = -2.0f;
  bounds[4].bounding_sphere.w = -3.0f;
  uint candidates[4] = {1, 2, 4, 3};
  gpu::StorageBuf *matrix_buf = GPU_storagebuf_create_ex(
      sizeof(matrices), matrices, GPU_USAGE_DYNAMIC, "rank_matrices");
  gpu::StorageBuf *bounds_buf = GPU_storagebuf_create_ex(
      sizeof(bounds), bounds, GPU_USAGE_DYNAMIC, "rank_bounds");
  gpu::StorageBuf *candidate_buf = GPU_storagebuf_create_ex(
      sizeof(candidates), candidates, GPU_USAGE_DYNAMIC, "rank_candidates");
  gpu::StorageBuf *rank_buf = GPU_storagebuf_create_ex(
      sizeof(candidates), nullptr, GPU_USAGE_DYNAMIC, "rank_output");
  gpu::Shader *shader = GPU_shader_create_from_info_name("draw_compute_transparent_sort");
  ASSERT_NE(shader, nullptr);
  GPU_shader_bind(shader);
  GPU_shader_uniform_1i(shader, "candidate_count", 4);
  const float4x4 identity = float4x4::identity();
  GPU_shader_uniform_mat4(shader, "view_matrix", identity.ptr());
  GPU_storagebuf_bind(matrix_buf, GPU_shader_get_ssbo_binding(shader, "matrix_buf"));
  GPU_storagebuf_bind(bounds_buf, GPU_shader_get_ssbo_binding(shader, "bounds_buf"));
  GPU_storagebuf_bind(candidate_buf, GPU_shader_get_ssbo_binding(shader, "candidate_ids"));
  GPU_storagebuf_bind(rank_buf, GPU_shader_get_ssbo_binding(shader, "ranked_ids"));
  GPU_storagebuf_clear(rank_buf, 0xFFFFFFFFu);
  GPU_compute_dispatch(shader, 1, 1, 1);
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  uint ranks[4];
  GPU_storagebuf_read(rank_buf, ranks);
  EXPECT_EQ(ranks[0], 2u);
  EXPECT_EQ(ranks[1], 3u);
  EXPECT_EQ(ranks[2], 1u);
  EXPECT_EQ(ranks[3], 0xFFFFFFFFu);
  GPU_shader_free(shader);
  GPU_storagebuf_free(matrix_buf);
  GPU_storagebuf_free(bounds_buf);
  GPU_storagebuf_free(candidate_buf);
  GPU_storagebuf_free(rank_buf);
}
DRAW_TEST(compute_transparent_global_rank)

}  // namespace blender::draw
