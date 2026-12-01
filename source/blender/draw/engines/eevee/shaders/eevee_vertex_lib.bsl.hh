/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "draw_shader_shared.hh"
#include "eevee_nodetree_vert_lib.bsl.hh"
#include "eevee_surf_common.bsl.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

namespace eevee {

/* One adapter is shared by surface, depth, shadow, and probe mesh shaders. */
void vertex_nodes_apply(KernelGlobals &kg,
                        const ObjectMatrices &obj,
                        float3 position,
                        float3 normal,
                        ShadingData &sd,
                        VertOutCommon &interp)
{
#ifdef MAT_VERTEX_NODES
  sd.vertex_position = position;
  sd.vertex_normal = normal;
  sd.vertex_tangent = vertex_tangent_load();

  float4x4 result = nodetree_vertex(kg, sd);
  interp.P = obj.point_object_to_world(result[0].xyz);

  float normal_length;
  float3 N = safe_normalize_and_get_length(obj.normal_object_to_world(result[1].xyz),
                                           normal_length);
  if (normal_length == 0.0f) {
    N = safe_normalize_and_get_length(obj.normal_object_to_world(normal), normal_length);
    if (normal_length == 0.0f) {
      N = float3(0.0f, 0.0f, 1.0f);
    }
  }
  float3 T = to_float3x3(obj.model) * result[2].xyz;
  float tangent_length;
  T = safe_normalize_and_get_length(T - N * dot(N, T), tangent_length);
  if (tangent_length == 0.0f) {
    /* Missing UVs and degenerate user bases get a deterministic orthogonal basis. */
    T = safe_normalize(
        cross(abs(N.z) < 0.999f ? float3(0.0f, 0.0f, 1.0f) : float3(0.0f, 1.0f, 0.0f), N));
  }
  interp.N = N;
  /* The normal-map node applies OBJECT_NEGATIVE_SCALE once when constructing B. */
  vertex_tangent_store(float4(T, result[2].w < 0.0f ? -1.0f : 1.0f));
  sd.P = interp.P;
  sd.N = sd.Ni = sd.Ng = N;
#endif
}

}  // namespace eevee
