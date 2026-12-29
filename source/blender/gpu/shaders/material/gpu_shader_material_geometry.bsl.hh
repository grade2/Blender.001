/* SPDX-FileCopyrightText: 2019-2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_material_interface.bsl.hh"
#include "gpu_shader_material_tangent.bsl.hh"

[[node]]
void node_geometry(float3 orco_attr,
                   KernelGlobals &kg,
                   ShadingData &sd,
                   float4 curvature_attr,
                   float3 &position,
                   float3 &normal,
                   float3 &tangent,
                   float3 &true_normal,
                   float3 &incoming,
                   float3 &parametric,
                   float &backfacing,
                   float &pointiness,
                   float &random_per_island,
                   float &curvature)
{
  /* handle perspective/orthographic */
  incoming = coordinate_impl(kg, sd, sd.P, sd.N).incoming;
  position = sd.P;
  normal = sd.N;
  true_normal = sd.Ng;

  if (sd.is_strand) {
    tangent = sd.curve_T;
  }
  else {
    tangent_orco_z(orco_attr, orco_attr);
    node_tangent(orco_attr, kg, sd, tangent);
  }

  parametric = float3(sd.barycentric_coords, 0.0f);
  backfacing = (FrontFacing) ? 0.0f : 1.0f;
  pointiness = 0.5f;
  random_per_island = 0.0f;
  curvature = curvature_attr.x;
}

[[node]]
void node_fragment_curvature(const ShadingData &sd, float &curvature)
{
  curvature = 0.0f;
#if defined(GPU_FRAGMENT_SHADER) || defined(GLSL_CPP_STUBS)
  const float3 px = gpu_dfdx(sd.P);
  const float3 py = gpu_dfdy(sd.P);
  const float3 nx = gpu_dfdx(sd.N);
  const float3 ny = gpu_dfdy(sd.N);
  const float xx = dot(px, px);
  const float xy = dot(px, py);
  const float yy = dot(py, py);
  const float3 area = cross(px, py);
  const float determinant = dot(area, area);
  if (determinant > max(xx * yy * 1e-6f, 1e-30f)) {
    /* Half the trace of the normal derivative in the surface tangent metric. */
    curvature = 0.5f * (yy * dot(px, nx) + xx * dot(py, ny) -
                        xy * (dot(px, ny) + dot(py, nx))) / determinant;
  }
#endif
}
