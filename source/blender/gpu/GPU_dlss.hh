/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_math_matrix_types.hh"
#include "BLI_math_vector_types.hh"

namespace blender::gpu {

class Texture;
struct DLSSFeature;

enum class DLSSQuality { Quality, Balanced, Performance, UltraPerformance, DLAA };

struct DLSSFrame {
  Texture *color;          /* Linear HDR RGBA16F, render extent. */
  Texture *depth;          /* Normal-Z R32F or D32F, render extent. */
  Texture *motion_vectors; /* RG16F, previous minus current, in render pixels, without jitter. */
  Texture *output;         /* RGBA16F storage image, output extent; DLSS does not preserve alpha. */
  float2 jitter;          /* Raster jitter in render pixels. */
  bool reset;
};

/** Query on the active GPU context before choosing the raster resolution. */
bool dlss_supported();
bool dlss_optimal_size(int2 output_extent, DLSSQuality quality, int2 &render_extent);
DLSSFeature *dlss_feature_create(int2 render_extent, int2 output_extent, DLSSQuality quality);
/** Record the native evaluation. A false return means output must not be consumed. */
bool dlss_evaluate(DLSSFeature *feature, const DLSSFrame &frame);
/** Accepts null; no active context required. Do not race use and destruction of a feature. */
void dlss_feature_free(DLSSFeature *feature);

/** Ray Reconstruction replaces Super Resolution for a frame; never evaluate both in series. */
struct DLSSRRFrame {
  DLSSFrame frame; /* Normal-Z hardware depth (D32F or copied into R32F). */
  Texture *normal_roughness; /* RGBA16F: signed world-space normal XYZ, linear roughness W. */
  Texture *diffuse_albedo;   /* RGBA16F: linear diffuse reflectance RGB. */
  Texture *specular_albedo;  /* RGBA16F: linear specular reflectance RGB. */
  float4x4 world_to_view;
  float4x4 view_to_clip;
  /** Optional RG16F reflected motion. Null uses the primary motion as an approximation. */
  Texture *specular_motion_vectors = nullptr;
};

bool dlss_rr_supported();
bool dlss_rr_optimal_size(int2 output_extent, DLSSQuality quality, int2 &render_extent);
/** Release with #dlss_feature_free. */
DLSSFeature *dlss_rr_feature_create(int2 render_extent,
                                    int2 output_extent,
                                    DLSSQuality quality);
/** Record RR evaluation. A false return means the output must not be consumed. */
bool dlss_rr_evaluate(DLSSFeature *feature, const DLSSRRFrame &frame);

}  // namespace blender::gpu
