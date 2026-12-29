/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "eevee_skinning.hh"
#include "eevee_shape_key.hh"
#include "eevee_shape_tangent.hh"
#include "eevee_skinning_bounds.hh"

#include <bit>

#include "BKE_action.hh"
#include "BKE_attribute.hh"
#include "BKE_customdata.hh"
#include "BKE_deform.hh"
#include "BKE_mesh.hh"
#include "BKE_mesh_topology_state.hh"
#include "BLI_implicit_sharing_ptr.hh"
#include "BLI_listbase.hh"
#include "BLI_math_matrix.hh"
#include "BLI_vector.hh"
#include "CLG_log.h"
#include "DNA_action_types.h"
#include "DNA_armature_types.h"
#include "DNA_meshdata_types.h"
#include "DNA_object_types.h"
#include "GPU_batch.hh"
#include "GPU_capabilities.hh"
#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "GPU_vertex_buffer.hh"
#include "draw_meshlet.hh"

namespace blender::eevee {

/* Mesh extractors publish immutable surface VBOs. Hold the handle, not its GPU storage,
 * so a newly extracted VBO cannot acquire the same address as last sync's input. */
struct SkinningOutput {
  std::unique_ptr<gpu::VertBuf, decltype(&GPU_vertbuf_handle_ref_remove)> source{
      nullptr, GPU_vertbuf_handle_ref_remove};
  gpu::VertBufPtr result;

  bool matches(const GPUVertFormat &format, const int corners) const
  {
    const GPUVertFormat &stored = *GPU_vertbuf_get_format(result.get());
    if (GPU_vertbuf_get_vertex_len(result.get()) != uint(corners) ||
        stored.stride != format.stride || stored.attr_len != format.attr_len ||
        stored.deinterleaved != format.deinterleaved)
    {
      return false;
    }
    /* Unused format bytes need not be initialized. Include active aliases, e.g. UV tangents. */
    for (const int i : IndexRange(format.attr_len)) {
      const GPUVertAttr &a = stored.attrs[i];
      const GPUVertAttr &b = format.attrs[i];
      if (a.type.format != b.type.format || a.offset != b.offset || a.name_len != b.name_len) {
        return false;
      }
      for (const int j : IndexRange(a.name_len)) {
        if (StringRef(GPU_vertformat_attr_name_get(&stored, &a, j)) !=
            GPU_vertformat_attr_name_get(&format, &b, j))
        {
          return false;
        }
      }
    }
    return true;
  }
};

/* Weak ownership keeps the identity unique without forcing a copy on the next edit. */
struct SkinningLayerVersion {
  WeakImplicitSharingPtr owner;
  int64_t version = 0;

  bool update(const ImplicitSharingInfo *info)
  {
    if (!info) {
      owner.reset();
      return false;
    }
    const bool unchanged = owner.get() == info && version == info->version();
    if (owner.get() != info) {
      info->add_weak_user();
      owner = WeakImplicitSharingPtr(info);
    }
    version = info->version();
    return unchanged;
  }
};

class SkinningCache {
 public:
  ShapeKeyCache shapes;
  ShapeTangentCache tangents;
  SkinningBounds bounds_cache;
  std::optional<Bounds<float3>> posed_bounds;
  const Mesh *sync_mesh = nullptr;
  Vector<uint> weights;
  Vector<int> group_slots;
  Vector<float4> palette_rows;
  gpu::StorageBuf *weight_buf = nullptr;
  gpu::StorageBuf *palette = nullptr;
  int corners = 0;
  int verts = 0;
  SkinningLayerVersion corner_version, weight_version;
  uint64_t mesh_revision = 0;
  bool scanned = false;
  bool binding_changed = false;
  bool pose_changed = false;
  Vector<SkinningOutput, 3> outputs;
  Map<draw::Batch *, std::unique_ptr<draw::Batch>> batches;

  ~SkinningCache()
  {
    if (weight_buf) {
      GPU_storagebuf_free(weight_buf);
    }
    if (palette) {
      GPU_storagebuf_free(palette);
    }
  }

  static int weight_slot(const MDeformWeight &dw, const Span<int> slots)
  {
    return dw.weight > 0 && slots.index_range().contains(dw.def_nr) ? slots[dw.def_nr] : -1;
  }

  /* A pose update can also tag the object geometry. Check the existing packed records in
   * place in that case. RNA may edit weights through previously acquired element pointers. */
  bool binding_matches(const Mesh &mesh, const Span<int> slots) const
  {
    const Span<int> indices = mesh.corner_verts();
    for (const int i : indices.index_range()) {
      if (weights[i] != uint(corners + indices[i])) {
        return false;
      }
    }
    const Span<MDeformVert> vertices = mesh.deform_verts();
    if (vertices.is_empty()) {
      return weights[corners] == weights[corners + verts];
    }
    for (const int i : vertices.index_range()) {
      const MDeformVert &vertex = vertices[i];
      uint j = weights[corners + i];
      const uint end = weights[corners + i + 1];
      for (const MDeformWeight &dw : Span<MDeformWeight>(vertex.dw, vertex.totweight)) {
        const int slot = weight_slot(dw, slots);
        if (slot >= 0) {
          if (j == end || weights[j] != uint(slot) ||
              weights[j + 1] != std::bit_cast<uint>(dw.weight))
          {
            return false;
          }
          j += 2;
        }
      }
      if (j != end) {
        return false;
      }
    }
    return true;
  }

  void prepare(const Object &object, const Object &rig, const Mesh &mesh)
  {
    batches.clear();
    const float4x4 to_rig = rig.world_to_object() * object.object_to_world();
    const float4x4 to_mesh = object.world_to_object() * rig.object_to_world();
    Vector<float4> rows;
    Vector<int> slots;
    for (const bDeformGroup &group : *BKE_object_defgroup_list(&object)) {
      const bPoseChannel *channel = BKE_pose_channel_find_name(rig.pose, group.name);
      const Bone *bone = channel ? channel->bone_get(rig) : nullptr;
      if (!bone || (bone->flag & BONE_NO_DEFORM)) {
        slots.append(-1);
        continue;
      }
      slots.append(int(rows.size()) / 3);
      const float4x4 mat = math::transpose(to_mesh * float4x4(channel->chan_mat) * to_rig);
      rows.append(mat[0]);
      rows.append(mat[1]);
      rows.append(mat[2]);
    }
    const bool shape_changed = shapes.prepare(object, mesh);
    sync_mesh = shapes.normal_mode ? &mesh : nullptr;
    if (rows.is_empty() && shapes.normal_mode) {
      /* Unweighted meshes still need their shape deformation. */
      rows.resize(3, float4(0.0f));
    }
    if (rows.is_empty()) {
      outputs.clear();
      corners = 0;
      return;
    }
    pose_changed = palette_rows.as_span() != rows.as_span();
    if (palette_rows.size() != rows.size()) {
      if (palette) {
        GPU_storagebuf_free(palette);
      }
      palette = GPU_storagebuf_create_ex(
          rows.size() * sizeof(float4), nullptr, GPU_USAGE_DYNAMIC, "Skin palette");
    }
    if (pose_changed) {
      palette_rows = std::move(rows);
      GPU_storagebuf_update(palette, palette_rows.data());
    }
    pose_changed |= shape_changed;

    const uint64_t revision = bke::mesh_data_eval_revision();
    const auto indices = mesh.attributes().lookup<int>(".corner_vert");
    const int layer = CustomData_get_active_layer_index(&mesh.vert_data, CD_MDEFORMVERT);
    const bool same_indices = corner_version.update(indices.sharing_info);
    const bool same_weights = weight_version.update(
        layer < 0 ? nullptr : mesh.vert_data.layers[layer].sharing_info);
    binding_changed = corners != mesh.corners_num || verts != mesh.verts_num ||
                      slots.as_span() != group_slots.as_span();
    scanned = !binding_changed && (mesh_revision != revision || !same_indices || !same_weights);
    if (scanned) {
      binding_changed = !binding_matches(mesh, slots);
    }
    mesh_revision = revision;
    if (!binding_changed) {
      return;
    }
    corners = mesh.corners_num;
    verts = mesh.verts_num;
    group_slots = std::move(slots);

    /* Corner -> offset pair -> variable length (matrix index, weight) records. */
    weights.clear();
    weights.reserve(corners + mesh.verts_num * 9 + 1);
    for (const int vertex : mesh.corner_verts()) {
      weights.append(uint(corners + vertex));
    }
    weights.resize(corners + mesh.verts_num + 1);
    const Span<MDeformVert> vertices = mesh.deform_verts();
    for (const int i : IndexRange(mesh.verts_num)) {
      weights[corners + i] = uint(weights.size());
      if (vertices.is_empty()) {
        continue;
      }
      const MDeformVert &vertex = vertices[i];
      for (const MDeformWeight &dw : Span<MDeformWeight>(vertex.dw, vertex.totweight)) {
        const int slot = weight_slot(dw, group_slots);
        if (slot >= 0) {
          weights.append(uint(slot));
          weights.append(std::bit_cast<uint>(dw.weight));
        }
      }
    }
    weights[corners + mesh.verts_num] = uint(weights.size());
    while (weights.size() % 4) {
      weights.append(0u);
    }
    if (weight_buf) {
      GPU_storagebuf_free(weight_buf);
    }
    weight_buf = GPU_storagebuf_create_ex(
        weights.size() * sizeof(uint), weights.data(), GPU_USAGE_STATIC, "Skin weights");
  }

  void dispatch(gpu::Shader *&single_shader, gpu::Shader *&surface_shader, gpu::Shader *&bound)
  {
    Vector<SkinningOutput, 3> previous = std::move(outputs);
    Map<gpu::VertBuf *, gpu::VertBuf *> replacements;
    Vector<int, 3> pending;
    int allocated = 0, skipped = 0;
    bool gpu_tangent = false;
    for (auto [src, dst] : batches.items()) {
      gpu::Batch *batch = dst->gpu_batch();
      GPU_batch_copy(batch, src->gpu_batch());
      for (gpu::VertBuf *&vbo : batch->verts) {
        if (!vbo) {
          break;
        }
        if (gpu::VertBuf **existing = replacements.lookup_ptr(vbo)) {
          vbo = *existing;
          continue;
        }
        const GPUVertFormat &format = *GPU_vertbuf_get_format(vbo);
        /* The UV editor aliases the active float2 UV layer as `pos`. Only match the
         * primary names and formats produced by the mesh surface extractors. */
        const StringRef name = GPU_vertformat_attr_name_get(&format, &format.attrs[0], 0);
        const auto type = format.attrs[0].type.format;
        const bool position = format.attr_len == 1 && name == "pos" &&
                              type == gpu::VertAttrType::SFLOAT_32_32_32;
        const bool direction = ELEM(type,
                                    gpu::VertAttrType::SNORM_10_10_10_2,
                                    gpu::VertAttrType::SNORM_16_16_16_16) &&
                               (name == "nor" || (!name.is_empty() && name[0] == 't'));
        if (!position && !direction) {
          continue;
        }
        outputs.append(SkinningOutput{});
        SkinningOutput &out = outputs.last();
        for (const int i : previous.index_range()) {
          if (previous[i].matches(format, corners)) {
            out = std::move(previous[i]);
            previous.remove_and_reorder(i);
            break;
          }
        }
        if (!out.result) {
          out.result.reset(GPU_vertbuf_create_on_device(format, corners));
          allocated++;
        }
        gpu::VertBuf *result = out.result.get();
        replacements.add_new(vbo, result);
        if (!binding_changed && !pose_changed && out.source.get() == vbo) {
          vbo = result;
          skipped++;
          continue;
        }
        if (out.source.get() != vbo) {
          GPU_vertbuf_handle_ref_add(vbo);
          out.source.reset(vbo);
        }
        pending.append(int(outputs.size() - 1));
        vbo = result;
      }
    }

    /* Source VBOs may appear in any order and may be shared by multiple materials. */
    const SkinningOutput *pos = nullptr, *nor = nullptr, *tan = nullptr;
    if (!shapes.normal_mode && pending.size() == 3 && GPU_max_compute_shader_storage_blocks() >= 8 &&
        GPU_max_shader_storage_buffer_bindings() >= 8)
    {
      for (const int i : pending) {
        const SkinningOutput &out = outputs[i];
        const GPUVertFormat &format = *GPU_vertbuf_get_format(out.source.get());
        if (format.attr_len != 1) {
          continue;
        }
        const StringRef name = GPU_vertformat_attr_name_get(&format, &format.attrs[0], 0);
        if (name == "pos") {
          pos = &out;
        }
        else if (name == "nor") {
          nor = &out;
        }
        else {
          tan = &out;
        }
      }
    }
    const bool fused = pos && nor && tan &&
                       GPU_vertbuf_get_format(nor->source.get())->attrs[0].type.format ==
                           GPU_vertbuf_get_format(tan->source.get())->attrs[0].type.format;
    if (!pending.is_empty()) {
      gpu::Shader *&shader = fused ? surface_shader : single_shader;
      if (!shader) {
        shader = GPU_shader_create_from_info_name(fused ? "eevee_skinning_surface" :
                                                          "eevee_skinning");
      }
      if (!bound) {
        GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
      }
      if (bound != shader) {
        GPU_shader_bind(shader);
        bound = shader;
      }
      GPU_storagebuf_bind(weight_buf, GPU_shader_get_ssbo_binding(shader, "skin_weights"));
      GPU_storagebuf_bind(palette, GPU_shader_get_ssbo_binding(shader, "skin_rows"));
      auto bind = [&](const SkinningOutput &out, const char *src, const char *dst) {
        GPU_vertbuf_bind_as_ssbo(out.source.get(), GPU_shader_get_ssbo_binding(shader, src));
        GPU_vertbuf_bind_as_ssbo(out.result.get(), GPU_shader_get_ssbo_binding(shader, dst));
      };
      if (fused) {
        bind(*pos, "pos_in", "pos_out");
        bind(*nor, "nor_in", "nor_out");
        bind(*tan, "tan_in", "tan_out");
        const int layout[2] = {corners,
                               int(GPU_vertbuf_get_format(nor->source.get())->stride / 4)};
        GPU_shader_uniform_2iv(shader, "surface_layout", layout);
        GPU_compute_dispatch(shader, std::min(65535, (corners + 127) / 128), 1, 1);
      }
      else {
        shapes.bind(shader, weight_buf);
        for (const int i : pending) {
          const SkinningOutput &out = outputs[i];
          const GPUVertFormat &format = *GPU_vertbuf_get_format(out.source.get());
          const int count = corners * int(format.attr_len);
          const StringRef name = GPU_vertformat_attr_name_get(&format, &format.attrs[0], 0);
          int mode = (name == "pos" || name == "nor") ? shapes.normal_mode : 0;
          gpu::StorageBuf *fans = weight_buf;
          if (sync_mesh && format.attr_len == 1 && format.attrs[0].name_len > 1 &&
              StringRef(GPU_vertformat_attr_name_get(&format, &format.attrs[0], 1)) ==
                  draw::shape_tangent_alias)
          {
            fans = tangents.ensure(*sync_mesh, shapes.normal_mode == 2);
            mode = -shapes.normal_mode;
            gpu_tangent = true;
          }
          GPU_storagebuf_bind(fans, GPU_shader_get_ssbo_binding(shader, "shape_fans"));
          GPU_shader_uniform_1i(shader, "shape_mode", mode);
          const int layout[3] = {corners, count, int(format.attrs[0].type.size() / 4)};
          bind(out, "skin_source", "skin_result");
          GPU_shader_uniform_3iv(shader, "skin_layout", layout);
          GPU_compute_dispatch(shader, std::min(65535, (count + 127) / 128), 1, 1);
        }
      }
    }
    sync_mesh = nullptr;
    static CLG_LogRef log = {"eevee.skinning"};
    CLOG_DEBUG(&log,
               "binding %s, allocated %d, dispatch %d, skipped %d, scan %d, fused %d, shapes %d, GPU tangent %d",
               binding_changed ? "rebuild" : "reuse",
               allocated,
               fused ? 1 : int(pending.size()),
               skipped,
               int(scanned),
               int(fused),
               shapes.normal_mode,
               int(gpu_tangent));
  }
};

void SkinningModule::begin_sync()
{
  previous_ = std::move(current_);
}

draw::Batch *SkinningModule::batch(const Object &object,
                                   const Object &rig,
                                   const Mesh &mesh,
                                   draw::Batch *source)
{
  if (!mesh.corners_num || !rig.pose) {
    return source;
  }
  const uint uid = object.id.orig_id ? object.id.orig_id->session_uid : object.id.session_uid;
  auto &entry = current_.lookup_or_add_cb(uid, [&]() {
    auto cache = previous_.pop_default(uid, {});
    if (!cache) {
      cache = std::make_shared<SkinningCache>();
    }
    cache->prepare(object, rig, mesh);
    cache->posed_bounds.reset();
    if (cache->corners) {
      Span<float3> positions = mesh.vert_positions();
      if (cache->shapes.normal_mode) {
        positions = Span(static_cast<const float3 *>(mesh.key->refkey->data), mesh.verts_num);
      }
      cache->posed_bounds = cache->bounds_cache.evaluate(positions,
                                                         cache->weights,
                                                         cache->corners,
                                                         cache->palette_rows,
                                                         cache->binding_changed,
                                                         cache->shapes.displacement_bounds());
    }
    return cache;
  });
  if (!entry->corners) {
    return source;
  }
  return entry->batches
      .lookup_or_add_cb(source, []() { return std::make_unique<draw::Batch>(GPU_batch_calloc()); })
      .get();
}

std::optional<Bounds<float3>> SkinningModule::bounds(const Object &object) const
{
  const uint uid = object.id.orig_id ? object.id.orig_id->session_uid : object.id.session_uid;
  const auto *cache = current_.lookup_ptr(uid);
  return cache ? (*cache)->posed_bounds : std::nullopt;
}

void SkinningModule::end_sync()
{
  previous_.clear();
  if (current_.is_empty()) {
    return;
  }
  gpu::Shader *bound = nullptr;
  for (const auto &entry : current_.values()) {
    if (entry->corners) {
      entry->shapes.evaluate(shape_shader_, bound);
      entry->dispatch(shader_, surface_shader_, bound);
    }
  }
  if (bound) {
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE | GPU_BARRIER_VERTEX_ATTRIB_ARRAY);
    GPU_shader_unbind();
  }
}

SkinningModule::~SkinningModule()
{
  if (shape_shader_) {
    GPU_shader_free(shape_shader_);
  }
  if (shader_) {
    GPU_shader_free(shader_);
  }
  if (surface_shader_) {
    GPU_shader_free(surface_shader_);
  }
}

}  // namespace blender::eevee
