/* SPDX-FileCopyrightText: 2022-2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "gpu_shader_compat.hh"

/* A bit out of place but needs to be included before . */
namespace eevee {

struct PipelineConstants {
  [[compilation_constant]] bool is_mesh;
  [[compilation_constant]] bool is_curves;
  [[compilation_constant]] bool is_pointcloud;
  [[compilation_constant]] bool is_gsplat;
  [[compilation_constant]] bool is_world;
  [[compilation_constant]] bool use_lighting_nodes;
  [[compilation_constant]] bool use_ambient_occlusion;
  [[compilation_constant]] bool use_velocity;
  [[compilation_constant]] bool use_transparency;
  [[compilation_constant]] bool use_clip_plane;
  [[compilation_constant]] bool use_diffuse;
  [[compilation_constant]] bool use_translucent;
  [[compilation_constant]] bool use_reflection;
  [[compilation_constant]] bool use_refraction;
  [[compilation_constant]] bool use_clearcoat;
  [[compilation_constant]] bool use_sss;
  [[compilation_constant]] bool use_aov_output;
  [[compilation_constant]] bool use_raycast;
  [[compilation_constant]] bool use_additional_data;
  [[compilation_constant]] bool is_volume_pipe;
  [[compilation_constant]] bool is_shadow_pipe;
  [[compilation_constant]] bool is_capture_pipe;
  [[compilation_constant]] bool is_occupancy_pipe;
  [[compilation_constant]] bool use_forward_lighting;
  [[compilation_constant]] bool use_previous_layer;
  [[compilation_constant]] bool use_ibl;
  [[compilation_constant]] bool use_probe_resources;
  [[compilation_constant]] bool use_multi_viewport;
  [[compilation_constant]] bool use_barycentric;
  [[compilation_constant]] bool use_instance_output;
  [[compilation_constant]] bool use_instance_distance;
  [[compilation_constant]] bool use_instance_smooth;
  [[compilation_constant]] bool use_instance_state;
  [[compilation_constant]] bool use_surface_screen_buffer;
  [[compilation_constant]] bool use_material_frame_buffer;
  [[compilation_constant]] bool use_material_frame_writer;
  [[compilation_constant]] int closure_bin_count;
  /* Same closure_bin_count but clamped to a minimum of 1. */
  [[compilation_constant]] int closure_bin_len;
};

}  // namespace eevee
