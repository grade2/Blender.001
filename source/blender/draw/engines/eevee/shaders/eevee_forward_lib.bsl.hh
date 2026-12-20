/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/**
 * Forward lighting evaluation: Lighting is evaluated during the geometry rasterization.
 *
 * This is used by alpha blended materials and materials using Shader to RGB nodes.
 */

#include "draw_model.bsl.hh"
#include "eevee_bxdf_microfacet.bsl.hh"
#include "eevee_colorspace_lib.bsl.hh"
#include "eevee_light_eval.bsl.hh"
#include "eevee_lightprobe.bsl.hh"
#include "eevee_lightprobe_plane.bsl.hh"
#include "eevee_nodetree_closures_lib.bsl.hh"
#include "eevee_nodetree_lib.bsl.hh"
#include "eevee_reverse_z_lib.bsl.hh"
#include "eevee_subsurface_lib.bsl.hh"
#include "gpu_shader_codegen_lib.bsl.hh"
#include "gpu_shader_math_matrix_construct.bsl.hh"

namespace eevee {

float3 forward_screen_reflection(KernelGlobals &kg,
                                 const ViewMatrices view,
                                 const ShadingData &sd,
                                 const float3 direction,
                                 const float roughness,
                                 const float3 probe_light)
{
  if (kg.pipe.use_previous_layer) [[static_branch]] {
    Ray ray;
    ray.origin = view.point_world_to_view(sd.P);
    ray.direction = view.normal_world_to_view(direction);
    ray.max_time = abs(view.far() - view.near());

    RayTraceData trace = kg.uniforms.raytrace_buf;
    const PreviousLayerRadiance &radiance = kg.previous_layer_radiance;
    trace.full_resolution_inv = 1.0f / float2(textureSize(radiance.previous_layer_radiance_tx, 0));
    const ScreenTraceHitData hit = raytrace_screen(view,
                                                   trace,
                                                   kg.uniforms.uniform_buf.hiz,
                                                   kg.previous_layer_hiz.hiz_prev_tx,
                                                   0.5f,
                                                   roughness,
                                                   false,
                                                   ray);
    if (!hit.valid || hit.hit_backface) {
      return probe_light;
    }
    const float2 uv = hit.ss_hit_P.xy;
    if (any(lessThanEqual(uv, float2(0.0f))) || any(greaterThanEqual(uv, float2(1.0f))))
    {
      return probe_light;
    }
    const float2 edge = min(uv, 1.0f - uv);
    const float confidence = smoothstep(0.0f, 0.05f, min(edge.x, edge.y));
    const float3 hit_light = textureLod(radiance.previous_layer_radiance_tx, uv, 0.0f).rgb;
    return mix(probe_light, hit_light, confidence);
  }
  else {
    return probe_light;
  }
}

/* Sample the same GGX lobe for planar probes and screen-space fallback. */
float3 forward_reflection(KernelGlobals &kg,
                          const ViewMatrices view,
                          const ShadingData &sd,
                          const ClosureUndetermined cl,
                          const float3 V,
                          const float3 probe_light,
                          const bool use_screen_reflection)
{
  if (kg.pipe.use_forward_lighting && !kg.pipe.is_occupancy_pipe) [[static_branch]] {
    const LightprobePlaneRenderData &planes = kg.lightprobe_planes;
    const int planar_id = planes.select_probe(sd.P, cl.N);
    if (planar_id == -1 && !use_screen_reflection) {
      return probe_light;
    }
    const float roughness = to_closure_reflection(cl).roughness;
    float3 direction;
    if (square(roughness) < square(BSDF_ROUGHNESS_THRESHOLD)) {
      direction = reflect(-V, cl.N);
    }
    else {
      const float2 noise = kg.util_tx.fetch(sd.frag_co.xy, UTIL_BLUE_NOISE_LAYER).rg;
      const float2 random = fract(noise + kg.sampling.rng_2D_get(SAMPLING_RAYTRACE_U));
      const float3x3 tangent_to_world = from_incident_vector(cl.N, V);
      const BsdfSample ray_sample = GGX::sample_reflection(
          sample_cylinder(random), V * tangent_to_world, square(roughness), true);
      direction = tangent_to_world * float3(ray_sample.direction);
    }
    if (dot(direction, sd.Ng) <= 0.0f) {
      return probe_light;
    }

    if (planar_id != -1) {
      const PlanarProbeData planar = planes.probe_planar_buf[planar_id];
      const float3 P = lightprobe::plane::parallax(planar, sd.P, direction);
      const float4 clip = view.point_world_to_homogenous(P);
      if (clip.w > 0.0f && all(lessThan(abs(clip.xy), float2(clip.w)))) {
        /* The planar view is flipped vertically to preserve handedness. */
        const float2 uv = view.ndc_to_screen(float2(clip.x, -clip.y) / clip.w);
        const float3 coord = float3(uv, planar.layer_id);
        if (textureLod(planes.planar_depth_tx, coord, 0.0f).r != reverse_z::read(1.0f)) {
          return textureLod(planes.planar_radiance_tx, coord, 0.0f).rgb;
        }
      }
    }
    if (!use_screen_reflection) {
      return probe_light;
    }
    return forward_screen_reflection(kg, view, sd, direction, roughness, probe_light);
  }
  return probe_light;
}

void forward_lighting_eval(KernelGlobals &kg,
                           const ShadingData &sd,
                           const ViewMatrices view,
                           uint resource_id,
                           Thickness thickness,
                           float2 frag_co,
                           bool use_screen_reflection,
                           float3 &radiance,
                           float3 &transmittance)
{
  const eevee::PipelineConstants &pipe = kg.pipe;
  if (pipe.use_probe_resources && !pipe.is_occupancy_pipe &&
      pipe.use_forward_lighting) [[static_branch]] {
    LightEvalIterator &lights = kg.light_eval;
    const Uniform &uni = kg.uniforms;
    LightprobeRenderData &lightprobes = kg.lightprobes;
    LightEvalData &srt = lights.inner;
    draw::Infos &infos = kg.infos;

    float vPz = dot(view.forward(), sd.P) - dot(view.forward(), view.position());
    float3 V = view.world_incident_vector(sd.P);

    light::EvalCtx<false> ctx;
    for (uint i = 0u; i < 3; i++) [[unroll]] {
      if (srt.constants.light_closure_eval_count_reflect > i) [[static_branch]] {
        ClosureUndetermined cl = sd.closure_get(pipe, uchar(i)).data;
        ctx.stack.cl[i] = light_eval_context_create(kg.util_tx, BsdfClosure::make(cl), V);
      }
    }

    ctx.P = sd.P;
    ctx.Ng = sd.Ng;
    ctx.texel = frag_co;
    ctx.thickness = thickness;

    /* TODO(fclem): If transmission (no SSS) is present, we could reduce LIGHT_CLOSURE_EVAL_COUNT
     * by 1 for this evaluation and skip evaluating the transmission closure twice. */
    ObjectInfos object_infos = infos.get(resource_id);
    ctx.receiver_light_set = receiver_light_set_get(object_infos);
    ctx.terminator_normal_offset = object_infos.shadow_terminator_normal_offset;
    ctx.terminator_geometry_offset = object_infos.shadow_terminator_geometry_offset;
    ctx.ray_count = uni.uniform_buf.shadow.ray_count;
    ctx.ray_step_count = uni.uniform_buf.shadow.step_count;

    lights.eval_reflection(ctx, vPz);

    if (srt.constants.light_closure_eval_count_transmit > 0) [[static_branch]] {
      ClosureUndetermined cl_transmit = sd.closure_get(pipe, 0).data;
      if (closure_has_transmission(cl_transmit.type) ||
          cl_transmit.type == CLOSURE_BSSRDF_BURLEY_ID)
      {
        light::EvalCtx<true> ctx_tr = light::init_from_reflect_ctx(ctx);
        ctx_tr.stack.cl[0] = light_eval_context_create_transmission(
            kg.util_tx, BsdfClosure::make(cl_transmit), V, thickness);

        /* NOTE: Only evaluates `stack.cl[0]`. */
        lights.eval_transmission(ctx_tr, vPz);

        if (cl_transmit.type == CLOSURE_BSSRDF_BURLEY_ID) {
          if (pipe.use_sss) [[static_branch]] {
            /* Apply transmission profile onto transmitted light and sum with reflected light. */
            float3 sss_profile = subsurface_transmission(
                kg.util_tx, to_closure_subsurface(cl_transmit).sss_radius, thickness.value());
            ctx.stack.cl[0].light_shadowed += ctx_tr.stack.cl[0].light_shadowed * sss_profile;
            ctx.stack.cl[0].light_unshadowed += ctx_tr.stack.cl[0].light_unshadowed * sss_profile;
          }
        }
        else {
          ctx.stack.cl[0].light_shadowed = ctx_tr.stack.cl[0].light_shadowed;
          ctx.stack.cl[0].light_unshadowed = ctx_tr.stack.cl[0].light_unshadowed;
        }
      }
    }

    LightProbeSample samp = lightprobes.load(frag_co, sd.P, sd.N, V);

    float clamp_indirect_sh = uni.uniform_buf.clamp.surface_indirect;
    samp.volume_irradiance = spherical_harmonics::clamp_energy(samp.volume_irradiance,
                                                               clamp_indirect_sh);

    /* Combine all radiance. */
    float3 radiance_direct = float3(0.0f);
    float3 radiance_indirect = float3(0.0f);

    for (uint i = 0u; i < 3; i++) [[unroll]] {
      if (srt.constants.light_closure_eval_count_reflect > i) [[static_branch]] {
        ClosureUndetermined cl = sd.closure_get_resolved(pipe, uchar(i), 1.0f);
        if (cl.weight() > CLOSURE_WEIGHT_CUTOFF) {
          float3 direct_light = ctx.stack.cl[i].light_shadowed;
          float3 indirect_light = lightprobes.eval(
              kg.util_tx, samp, BsdfClosure::make(cl), sd.P, V, thickness);

          if (kg.pipe.use_reflection) [[static_branch]] {
            if (cl.type == CLOSURE_BSDF_MICROFACET_GGX_REFLECTION_ID) {
              indirect_light = forward_reflection(
                  kg, view, sd, cl, V, indirect_light, use_screen_reflection);
            }
          }

          if ((cl.type == CLOSURE_BSDF_TRANSLUCENT_ID ||
               cl.type == CLOSURE_BSDF_MICROFACET_GGX_REFRACTION_ID) &&
              (thickness.value() != 0.0f))
          {
            /* We model two transmission event, so the surface color need to be applied twice. */
            cl.color *= cl.color;
          }

          radiance_direct += direct_light * cl.color;
          radiance_indirect += indirect_light * cl.color;
        }
      }
    }
    /* Light clamping. */
    float clamp_direct = uni.uniform_buf.clamp.surface_direct;
    float clamp_indirect = uni.uniform_buf.clamp.surface_indirect;

    radiance_direct = colorspace::brightness_clamp_max(radiance_direct, clamp_direct);
    radiance_indirect = colorspace::brightness_clamp_max(radiance_indirect, clamp_indirect);

    radiance_direct *= uni.uniform_buf.clamp.direct_scale;
    radiance_indirect *= uni.uniform_buf.clamp.indirect_scale;

    radiance = radiance_direct + radiance_indirect + sd.emission;

    transmittance = sd.transmittance;
  }
  else {
    radiance = float3(0.0f);
    transmittance = float3(0.0f);
  }
}

}  // namespace eevee
