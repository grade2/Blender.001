/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "BKE_camera.h"
#include "BLI_math_matrix_types.hh"

namespace blender::compositor {

struct ViewportCamera {
  CameraParams parameters;
  float4x4 view_to_world;
  float2 extent;

  /* Identity for the virtual camera on existing Object sockets, never a scene object. */
  static Object *socket_object();
};

}  // namespace blender::compositor
