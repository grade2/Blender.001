/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <bit>
#include <cstring>
#include <memory>

#include "BKE_deform.hh"
#include "BKE_mesh_types.hh"
#include "BKE_object.hh"
#include "BKE_shape_key_delta.hh"
#include "BLI_bounds_types.hh"
#include "BLI_listbase.hh"
#include "BLI_math_vector.hh"
#include "BLI_vector.hh"
#include "DNA_mesh_types.h"
#include "DNA_meshdata_types.h"
#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"

namespace blender::eevee {

/** Per-object sparse deformation. Slider changes never rebuild the vertex records. */
class ShapeKeyCache {
  using Buffer = std::unique_ptr<gpu::StorageBuf, decltype(&GPU_storagebuf_free)>;
  Buffer records_{nullptr, GPU_storagebuf_free};
  Buffer sliders_{nullptr, GPU_storagebuf_free};
  Buffer positions_{nullptr, GPU_storagebuf_free};
  Vector<float> values_;
  Vector<Bounds<float3>> ranges_;
  Vector<float3> coordinates_;
  Vector<int> references_, masks_, corners_;
  Vector<float> mask_weights_;
  int vertex_count_ = 0;
  bool dirty_ = false;

  void rebuild(const Mesh &mesh, const Span<const KeyBlock *> blocks)
  {
    /* Each vertex header holds basis.xyz and a half-open range of sparse records.
     * The remaining header words address incident triangles for smooth normals. */
    const int n = mesh.verts_num;
    ranges_.clear();
    ranges_.resize(blocks.size(), Bounds<float3>(float3(0.0f)));
    Vector<uint> data;
    data.resize(7 * n + mesh.corners_num);
    Vector<int> counts(n, 0);
    for (const int vertex : corners_) {
      counts[vertex]++;
    }
    int offset = 7 * n;
    for (int i = 0; i < n; i++) {
      const float3 base = static_cast<const float3 *>(mesh.key->refkey->data)[i];
      const int header = i * 7;
      for (int axis = 0; axis < 3; axis++) {
        data[header + axis] = std::bit_cast<uint>(base[axis]);
      }
      data[header + 3] = uint(data.size());
      for (const int k : blocks.index_range()) {
        const KeyBlock &block = *blocks[k];
        if (&block == mesh.key->refkey) {
          continue;
        }
        float3 delta = bke::shape_key_delta(block, *blocks[references_[k]], i);
        if (masks_[k] >= 0) {
          delta *= mask_weights_[masks_[k] * n + i];
        }
        ranges_[k].min = math::min(ranges_[k].min, delta);
        ranges_[k].max = math::max(ranges_[k].max, delta);
        if (delta == float3(0.0f)) {
          continue;
        }
        data.append(uint(k));
        for (int axis = 0; axis < 3; axis++) {
          data.append(std::bit_cast<uint>(delta[axis]));
        }
      }
      data[header + 4] = uint(data.size());
      data[header + 5] = uint(offset);
      offset += counts[i];
      data[header + 6] = uint(offset);
    }
    for (const int corner : corners_.index_range()) {
      const int vertex = corners_[corner];
      data[data[vertex * 7 + 6] - counts[vertex]--] = uint(corner);
    }
    while (data.size() % 4) {
      data.append(0u);
    }
    records_.reset(GPU_storagebuf_create_ex(data.size() * sizeof(uint), data.data(),
                                            GPU_USAGE_STATIC, "Shape records"));
    positions_.reset(GPU_storagebuf_create_ex(n * sizeof(float4), nullptr,
                                              GPU_USAGE_DYNAMIC, "Shape positions"));
    vertex_count_ = n;
  }

 public:
  int normal_mode = 0;

  Bounds<float3> displacement_bounds() const
  {
    Bounds<float3> result(float3(0.0f));
    for (const int k : ranges_.index_range()) {
      const float3 a = ranges_[k].min * values_[k];
      const float3 b = ranges_[k].max * values_[k];
      result.min += math::min(a, b);
      result.max += math::max(a, b);
    }
    return result;
  }

  bool prepare(const Object &object, const Mesh &mesh)
  {
    const Mesh *input = BKE_object_get_pre_modified_mesh(&object);
    if (!input || !bke::use_gpu_shape_keys(object, *input)) {
      const bool changed = normal_mode != 0;
      if (changed) {
        *this = ShapeKeyCache{};
      }
      return changed;
    }
    const int mode = input->normals_domain() == bke::MeshNormalDomain::Face ? 1 : 2;
    const int n = mesh.verts_num;
    Vector<const KeyBlock *> blocks;
    Vector<float> values, weights;
    Vector<int> refs, masks;
    const Span<MDeformVert> dverts = mesh.deform_verts();
    for (const KeyBlock &block : input->key->block) {
      blocks.append(&block);
      values.append((block.flag & KEYBLOCK_MUTE) ? 0.0f : block.curval);
      refs.append(block.relative);
      const int group = !block.vgroup[0] || dverts.is_empty() ?
                            -1 : BKE_object_defgroup_name_index(&object, block.vgroup);
      masks.append(group < 0 ? -1 : int(weights.size() / n));
      if (group >= 0) {
        for (const MDeformVert &dv : dverts) {
          weights.append(BKE_defvert_find_weight(&dv, group));
        }
      }
    }
    /* KeyBlock coordinates can be edited in place through RNA, without changing the
     * allocation identity. Compare contiguous data before rebuilding sparse records. */
    bool rebuild_needed = n != vertex_count_ || refs.as_span() != references_.as_span() ||
                          masks.as_span() != masks_.as_span() || weights.as_span() != mask_weights_.as_span() ||
                          mesh.corner_verts() != corners_.as_span();
    coordinates_.resize(blocks.size() * n);
    for (const int k : blocks.index_range()) {
      float3 *dst = coordinates_.data() + k * n;
      if (rebuild_needed || std::memcmp(dst, blocks[k]->data, n * sizeof(float3)) != 0) {
        std::memcpy(dst, blocks[k]->data, n * sizeof(float3));
        rebuild_needed = true;
      }
    }
    if (rebuild_needed) {
      references_ = std::move(refs);
      masks_ = std::move(masks);
      mask_weights_ = std::move(weights);
      corners_ = Vector<int>(mesh.corner_verts());
      rebuild(mesh, blocks);
    }
    while (values.size() % 4) {
      values.append(0.0f);
    }
    const bool changed = values_.as_span() != values.as_span();
    if (changed) {
      if (values_.size() != values.size()) {
        sliders_.reset(GPU_storagebuf_create_ex(values.size() * sizeof(float), nullptr,
                                                GPU_USAGE_DYNAMIC, "Shape sliders"));
      }
      values_ = std::move(values);
      GPU_storagebuf_update(sliders_.get(), values_.data());
    }
    dirty_ = changed || rebuild_needed || normal_mode != mode;
    normal_mode = mode;
    return dirty_;
  }

  void evaluate(gpu::Shader *&shader, gpu::Shader *&bound)
  {
    if (!dirty_) {
      return;
    }
    if (!shader) {
      shader = GPU_shader_create_from_info_name("eevee_shape_key");
    }
    GPU_shader_bind(shader);
    bound = shader;
    GPU_storagebuf_bind(records_.get(), GPU_shader_get_ssbo_binding(shader, "shape_records"));
    GPU_storagebuf_bind(sliders_.get(), GPU_shader_get_ssbo_binding(shader, "shape_sliders"));
    GPU_storagebuf_bind(positions_.get(), GPU_shader_get_ssbo_binding(shader, "shape_positions"));
    GPU_shader_uniform_1i(shader, "vertex_count", vertex_count_);
    GPU_compute_dispatch(shader, std::min(65535, (vertex_count_ + 127) / 128), 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
    dirty_ = false;
  }

  void bind(gpu::Shader *shader, gpu::StorageBuf *dummy) const
  {
    GPU_storagebuf_bind(normal_mode ? records_.get() : dummy,
                        GPU_shader_get_ssbo_binding(shader, "shape_records"));
    GPU_storagebuf_bind(normal_mode ? positions_.get() : dummy,
                        GPU_shader_get_ssbo_binding(shader, "shape_positions"));
  }
};

}  // namespace blender::eevee
