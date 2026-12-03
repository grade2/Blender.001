/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BLI_math_vector_types.hh"

namespace blender::gpu {

class Texture;
struct DLSSFeature;

enum class DLSSQuality { Quality, Balanced, Performance, UltraPerformance };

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

}  // namespace blender::gpu
