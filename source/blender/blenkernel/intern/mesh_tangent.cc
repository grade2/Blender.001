/* SPDX-FileCopyrightText: 2001-2002 NaN Holding BV. All rights reserved.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Functions to evaluate mesh tangents.
 */

#include "MEM_guardedalloc.h"

#include "BLI_hash.hh"
#include "BLI_math_geom_c.hh"
#include "BLI_math_vector_c.hh"
#include "BLI_memory_cache.hh"
#include "BLI_memory_counter.hh"
#include "BLI_memory_utils.hh"
#include "BLI_task.hh"

#include "BKE_mesh_tangent.hh"
#include "BKE_report.hh"

#include "mikktspace.hh"

#include "BLI_strict_flags.hh" /* IWYU pragma: keep. Keep last. */

/* -------------------------------------------------------------------- */
/** \name Mesh Tangent Calculations (Single Layer)
 * \{ */

namespace blender::bke::mesh {

/* A bucket is only a reuse hint. MikkTSpace checks the actual corner inputs and welded
 * connectivity before reusing anything, even for unrelated meshes with the same key. */
template<typename MeshT> struct TangentCacheKey : GenericKey {
  int64_t faces_num;
  uint64_t bucket;

  uint64_t hash() const override
  {
    return get_default_hash(faces_num, bucket);
  }

  bool equal_to(const GenericKey &other) const override
  {
    const auto *key = dynamic_cast<const TangentCacheKey *>(&other);
    return key && key->faces_num == faces_num && key->bucket == bucket;
  }

  std::unique_ptr<GenericKey> to_storable() const override
  {
    return std::make_unique<TangentCacheKey>(*this);
  }
};

template<typename MeshT> struct TangentCacheValue : memory_cache::CachedValue {
  mutable std::atomic_flag in_use = ATOMIC_FLAG_INIT;
  mutable typename mikk::Mikktspace<MeshT>::TriangleCache cache;
  int64_t capacity;

  void count_memory(MemoryCounter &memory) const override
  {
    memory.add(capacity);
  }
};

template<typename MeshT> static void calc_uv_tangents_mikk(MeshT &mesh, const int64_t layer)
{
  mikk::Mikktspace<MeshT> mikk(mesh);
  const int64_t faces_num = mesh.faces.size();
  if (faces_num <= 10000 || mesh.corner_verts.size() != faces_num * 3 || mesh.uv_map.is_empty()) {
    mikk.genTangSpace();
    return;
  }

  /* Do not key by animated positions, normals or UVs. Partition by topology samples and
   * layer index so layers evaluated in parallel normally have independent storage. */
  TangentCacheKey<MeshT> key;
  key.faces_num = faces_num;
  key.bucket = get_default_hash(
      layer, mesh.corner_verts.first(), mesh.corner_verts[faces_num], mesh.corner_verts.last());
  using Value = TangentCacheValue<MeshT>;
  const auto entry = memory_cache::get<Value>(key, [&]() {
    auto value = std::make_unique<Value>();
    value->capacity = int64_t(value->cache.maxBytes(size_t(faces_num)));
    return value;
  });
  /* Do not block a task scheduler worker when two extractions use the same bucket. */
  if (entry->in_use.test_and_set(std::memory_order_acquire)) {
    mikk.genTangSpace();
    return;
  }
  BLI_SCOPED_DEFER([&] { entry->in_use.clear(std::memory_order_release); });
  mikk.genTangSpace(&entry->cache);
}

struct MeshToTangentQuadsTris {
  Span<float3> positions;
  OffsetIndices<int> faces;
  Span<int> corner_verts;
  Span<float3> corner_normals;
  Span<float2> uv_map;
  MutableSpan<float4> tangents;

  uint GetNumFaces()
  {
    return uint(this->faces.size());
  }

  uint GetNumVerticesOfFace(const uint face_num)
  {
    return uint(this->faces[face_num].size());
  }

  mikk::float3 GetPosition(const uint face_num, const uint vert_num)
  {
    const uint loop_idx = uint(this->faces[face_num].start()) + vert_num;
    return mikk::float3(this->positions[this->corner_verts[loop_idx]]);
  }

  mikk::float3 GetTexCoord(const uint face_num, const uint vert_num)
  {
    const float *uv = this->uv_map[uint(this->faces[face_num].start()) + vert_num];
    return mikk::float3(uv[0], uv[1], 1.0f);
  }

  mikk::float3 GetNormal(const uint face_num, const uint vert_num)
  {
    return mikk::float3(this->corner_normals[uint(this->faces[face_num].start()) + vert_num]);
  }

  void SetTangentSpace(const uint face_num, const uint vert_num, mikk::float3 T, bool orientation)
  {
    float *p_res = this->tangents[uint(this->faces[face_num].start()) + vert_num];
    copy_v4_fl4(p_res, T.x, T.y, T.z, orientation ? 1.0f : -1.0f);
  }

  bool has_uv() const
  {
    return true;
  }
};

void calc_uv_tangent_tris_quads(const Span<float3> vert_positions,
                                const OffsetIndices<int> faces,
                                const Span<int> corner_verts,
                                const Span<float3> corner_normals,
                                const Span<float2> uv_map,
                                MutableSpan<float4> results,
                                ReportList *reports)
{
  MeshToTangentQuadsTris mesh_to_tangent;
  mesh_to_tangent.positions = vert_positions;
  mesh_to_tangent.faces = faces;
  mesh_to_tangent.corner_verts = corner_verts;
  mesh_to_tangent.corner_normals = corner_normals;
  mesh_to_tangent.uv_map = uv_map;
  mesh_to_tangent.tangents = results;

  /* First check we do have a tris/quads only mesh. */
  for (const int64_t i : faces.index_range()) {
    if (faces[i].size() > 4) {
      BKE_report(
          reports, RPT_ERROR, "Tangent space can only be computed for tris/quads, aborting");
      return;
    }
  }

  calc_uv_tangents_mikk(mesh_to_tangent, 0);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Mesh Tangent Calculations (All Layers)
 * \{ */

/* Necessary complexity to handle corner_tris as quads for correct tangents. */
#define USE_TRI_DETECT_QUADS

struct SGLSLMeshToTangent {
  Span<float3> positions;
  OffsetIndices<int> faces;
  Span<int> corner_verts;
  Span<int3> corner_tris;
  Span<int> tri_faces;
  Span<float3> vert_normals;
  Span<float3> face_normals;
  Span<float3> corner_normals;
  Span<float2> uv_map;
  Span<float3> orco;
  Span<bool> sharp_faces;
  MutableSpan<float4> tangents;

#ifdef USE_TRI_DETECT_QUADS
  /* map from 'fake' face index to corner_tris,
   * quads will point to the first corner_tris of the quad */
  const int *face_as_quad_map;
  int num_face_as_quad_map;
#endif

  uint GetNumFaces()
  {
#ifdef USE_TRI_DETECT_QUADS
    return uint(this->num_face_as_quad_map);
#else
    return uint(this->corner_tris.size());
#endif
  }

  uint GetNumVerticesOfFace(const uint face_num)
  {
#ifdef USE_TRI_DETECT_QUADS
    if (this->face_as_quad_map) {
      const int face_index = this->tri_faces[this->face_as_quad_map[face_num]];
      if (this->faces[face_index].size() == 4) {
        return 4;
      }
    }
    return 3;
#else
    UNUSED_VARS(pContext, face_num);
    return 3;
#endif
  }

  uint GetLoop(const uint face_num, const uint vert_num, int3 &tri, int &face_index)
  {
#ifdef USE_TRI_DETECT_QUADS
    if (face_as_quad_map) {
      tri = this->corner_tris[face_as_quad_map[face_num]];
      face_index = this->tri_faces[face_as_quad_map[face_num]];
      if (this->faces[face_index].size() == 4) {
        return uint(this->faces[face_index][vert_num]);
      }
      /* fall through to regular triangle */
    }
    else {
      tri = this->corner_tris[face_num];
      face_index = this->tri_faces[face_num];
    }
#else
    tri = &this->corner_tris[face_num];
#endif

    /* Safe to suppress since the way `face_as_quad_map` is used
     * prevents out-of-bounds reads on the 4th component of the `int3`. */
#ifdef __GNUC__
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Warray-bounds"
#endif

    return uint(tri[int(vert_num)]);

#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif
  }

  mikk::float3 GetPosition(const uint face_num, const uint vert_num)
  {
    int3 tri;
    int face_index;
    uint loop_index = this->GetLoop(face_num, vert_num, tri, face_index);
    return mikk::float3(this->positions[this->corner_verts[loop_index]]);
  }

  mikk::float3 GetTexCoord(const uint face_num, const uint vert_num)
  {
    int3 tri;
    int face_index;
    uint loop_index = this->GetLoop(face_num, vert_num, tri, face_index);
    if (has_uv()) {
      const float2 &uv = this->uv_map[loop_index];
      return mikk::float3(uv[0], uv[1], 1.0f);
    }
    const float *l_orco = this->orco[this->corner_verts[loop_index]];
    float u, v;
    map_to_sphere(&u, &v, l_orco[0], l_orco[1], l_orco[2]);
    return mikk::float3(u, v, 1.0f);
  }

  mikk::float3 GetNormal(const uint face_num, const uint vert_num)
  {
    int3 tri;
    int face_index;
    uint loop_index = this->GetLoop(face_num, vert_num, tri, face_index);
    if (!this->corner_normals.is_empty()) {
      return mikk::float3(this->corner_normals[loop_index]);
    }
    if (!this->sharp_faces.is_empty() && this->sharp_faces[face_index]) { /* flat */
      if (!this->face_normals.is_empty()) {
        return mikk::float3(this->face_normals[face_index]);
      }
#ifdef USE_TRI_DETECT_QUADS
      const IndexRange face = this->faces[face_index];
      float normal[3];
      if (face.size() == 4) {
        normal_quad_v3(normal,
                       this->positions[this->corner_verts[face[0]]],
                       this->positions[this->corner_verts[face[1]]],
                       this->positions[this->corner_verts[face[2]]],
                       this->positions[this->corner_verts[face[3]]]);
      }
      else
#endif
      {
        normal_tri_v3(normal,
                      this->positions[this->corner_verts[tri[0]]],
                      this->positions[this->corner_verts[tri[1]]],
                      this->positions[this->corner_verts[tri[2]]]);
      }
      return mikk::float3(normal);
    }
    return mikk::float3(this->vert_normals[this->corner_verts[loop_index]]);
  }

  void SetTangentSpace(const uint face_num, const uint vert_num, mikk::float3 T, bool orientation)
  {
    int3 tri;
    int face_index;
    uint loop_index = this->GetLoop(face_num, vert_num, tri, face_index);
    copy_v4_fl4(this->tangents[loop_index], T.x, T.y, T.z, orientation ? 1.0f : -1.0f);
  }

  bool has_uv() const
  {
    return !this->uv_map.is_empty();
  }
};

static void calc_face_as_quad_map(const OffsetIndices<int> faces,
                                  const Span<int3> corner_tris,
                                  const Span<int> corner_tri_faces,
                                  int &num_face_as_quad_map,
                                  int *&face_as_quad_map)
{
#ifdef USE_TRI_DETECT_QUADS
  if (corner_tris.size() != faces.size()) {
    /* Over allocate, since we don't know how many ngon or quads we have. */

    /* Map fake face index to corner_tris. */
    face_as_quad_map = MEM_new_array_uninitialized<int>(size_t(corner_tris.size()), __func__);
    int k, j;
    for (k = 0, j = 0; j < int(corner_tris.size()); k++, j++) {
      face_as_quad_map[k] = j;
      /* step over all quads */
      if (faces[corner_tri_faces[j]].size() == 4) {
        j++; /* Skips the next corner_tri. */
      }
    }
    num_face_as_quad_map = k;
  }
  else {
    num_face_as_quad_map = int(corner_tris.size());
  }
#else
  num_face_as_quad_map = 0;
  face_as_quad_map = nullptr;
#endif
}

Array<Array<float4>> calc_uv_tangents(const Span<float3> vert_positions,
                                      const OffsetIndices<int> faces,
                                      const Span<int> corner_verts,
                                      const Span<int3> corner_tris,
                                      const Span<int> corner_tri_faces,
                                      const Span<bool> sharp_faces,
                                      const Span<float3> vert_normals,
                                      const Span<float3> face_normals,
                                      const Span<float3> corner_normals,
                                      const Span<Span<float2>> uv_maps)
{
  if (corner_tris.is_empty()) {
    return {};
  }

  int num_face_as_quad_map;
  int *face_as_quad_map = nullptr;
  calc_face_as_quad_map(
      faces, corner_tris, corner_tri_faces, num_face_as_quad_map, face_as_quad_map);

  Array<Array<float4>> results(uv_maps.size());
  threading::parallel_for(uv_maps.index_range(), 1, [&](const IndexRange range) {
    for (const int64_t i : range) {
      SGLSLMeshToTangent mesh2tangent{};
      mesh2tangent.positions = vert_positions;
      mesh2tangent.faces = faces;
      mesh2tangent.corner_verts = corner_verts;
      mesh2tangent.corner_tris = corner_tris;
      mesh2tangent.tri_faces = corner_tri_faces;
      mesh2tangent.sharp_faces = sharp_faces;
      mesh2tangent.vert_normals = vert_normals;
      mesh2tangent.face_normals = face_normals;
      mesh2tangent.corner_normals = corner_normals;
      mesh2tangent.uv_map = uv_maps[i];
      mesh2tangent.orco = vert_positions;

      mesh2tangent.face_as_quad_map = face_as_quad_map;
      mesh2tangent.num_face_as_quad_map = num_face_as_quad_map;

      results[i].reinitialize(corner_verts.size());
      mesh2tangent.tangents = results[i];

      calc_uv_tangents_mikk(mesh2tangent, i);
    }
  });

  MEM_SAFE_DELETE(face_as_quad_map);

  return results;
}

Array<float4> calc_orco_tangents(const Span<float3> vert_positions,
                                 const OffsetIndices<int> faces,
                                 const Span<int> corner_verts,
                                 const Span<int3> corner_tris,
                                 const Span<int> corner_tri_faces,
                                 const Span<bool> sharp_faces,
                                 const Span<float3> vert_normals,
                                 const Span<float3> face_normals,
                                 const Span<float3> corner_normals,
                                 const Span<float3> vert_orco)
{
  if (corner_tris.is_empty()) {
    return {};
  }

  int num_face_as_quad_map;
  int *face_as_quad_map = nullptr;
  calc_face_as_quad_map(
      faces, corner_tris, corner_tri_faces, num_face_as_quad_map, face_as_quad_map);

  Array<float4> results(corner_verts.size());
  SGLSLMeshToTangent mesh2tangent{};
  mesh2tangent.positions = vert_positions;
  mesh2tangent.faces = faces;
  mesh2tangent.corner_verts = corner_verts;
  mesh2tangent.corner_tris = corner_tris;
  mesh2tangent.tri_faces = corner_tri_faces;
  mesh2tangent.vert_normals = vert_normals;
  mesh2tangent.face_normals = face_normals;
  mesh2tangent.corner_normals = corner_normals;
  mesh2tangent.sharp_faces = sharp_faces;
  mesh2tangent.orco = vert_orco;

  mesh2tangent.face_as_quad_map = face_as_quad_map;
  mesh2tangent.num_face_as_quad_map = num_face_as_quad_map;

  mesh2tangent.tangents = results;

  mikk::Mikktspace<SGLSLMeshToTangent> mikk(mesh2tangent);
  mikk.genTangSpace();

  MEM_SAFE_DELETE(face_as_quad_map);

  return results;
}

}  // namespace blender::bke::mesh

/** \} */
