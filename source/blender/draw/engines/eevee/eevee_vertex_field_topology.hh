/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>

#include "BKE_attribute.hh"
#include "BKE_mesh.hh"
#include "GPU_index_buffer.hh"
#include "GPU_storage_buffer.hh"

namespace blender::eevee {

/** Track point correspondence and choose one stable face-corner per point and material slot. */
struct MaterialFrameBufferTopology {
  struct Input {
    gpu::IndexBufPtr owners;
    std::unique_ptr<gpu::StorageBuf, decltype(&GPU_storagebuf_free)> buffer{nullptr,
                                                                         GPU_storagebuf_free};
    int64_t records = 0;
    bool used = false;
  };

  /* Keep independent snapshots: RNA can edit through existing pointers, and position-only
   * changes also bump the global mesh revision. Only these arrays determine the records. */
  Array<int2> edges;
  Array<int> corner_verts;
  Array<int> face_offsets;
  Array<int> materials;
  const int points_num;
  bool used = false;
  Array<Input> inputs;
  uint64_t fingerprint = 14695981039346656037ull;
  Vector<Vector<int>> slot_point_corners;
  Vector<int2> adjacency;
  Vector<int> neighbors;

  MaterialFrameBufferTopology(const Mesh &mesh, const int material_slots)
      : edges(mesh.edges()),
        corner_verts(mesh.corner_verts()),
        face_offsets(mesh.face_offsets()),
        materials(material_indices(mesh)),
        points_num(mesh.verts_num),
        inputs(material_slots),
        slot_point_corners(material_slots, Vector<int>(mesh.verts_num, -1))
  {
    const auto hash = [&](const int value) {
      fingerprint = (fingerprint ^ uint32_t(value)) * 1099511628211ull;
    };

    const OffsetIndices faces = mesh.faces();
    hash(mesh.verts_num);
    hash(mesh.faces_num);
    hash(mesh.corners_num);
    hash(mesh.edges_num);
    Vector<Vector<int>> point_neighbors(mesh.verts_num);
    for (const int2 edge : edges) {
      hash(edge.x);
      hash(edge.y);
      if (edge.x != edge.y) {
        point_neighbors[edge.x].append(edge.y);
        point_neighbors[edge.y].append(edge.x);
      }
    }
    for (Vector<int> &connected : point_neighbors) {
      std::sort(connected.begin(), connected.end());
      const auto last = std::unique(connected.begin(), connected.end());
      connected.resize(int(last - connected.begin()));
      if (neighbors.size() + connected.size() > INT_MAX) {
        /* An empty adjacency table makes draw reject the state before packing offsets. */
        adjacency.clear();
        neighbors.clear();
        break;
      }
      adjacency.append(int2(int(neighbors.size()), int(connected.size())));
      neighbors.extend(connected);
    }
    for (const int point : corner_verts) {
      hash(point);
    }
    for (const int face : faces.index_range()) {
      const int slot = materials.is_empty() ? 0 : std::clamp(materials[face], 0, material_slots - 1);
      hash(faces[face].size());
      hash(slot);
      for (const int corner : faces[face]) {
        int &representative = slot_point_corners[slot][corner_verts[corner]];
        if (representative == -1) {
          representative = corner;
        }
      }
    }
  }

  static VArraySpan<int> material_indices(const Mesh &mesh)
  {
    return VArraySpan<int>(*mesh.attributes().lookup<int>("material_index", bke::AttrDomain::Face));
  }

  bool matches(const Mesh &mesh, const int slots) const
  {
    return mesh.verts_num == points_num && slots == inputs.size() &&
           mesh.face_offsets() == face_offsets.as_span() &&
           mesh.corner_verts() == corner_verts.as_span() &&
           mesh.edges().cast<int>() == edges.as_span().cast<int>() &&
           material_indices(mesh) == materials.as_span();
  }
};

/* Each corner points to its smooth fan and to its two winding-ordered neighbors. */
static Vector<int4> instance_normal_fans(const Mesh &mesh, const int slot, const int slots)
{
  const auto faces = mesh.faces();
  const auto verts = mesh.corner_verts();
  const auto attributes = mesh.attributes();
  const VArray<int> materials = *attributes.lookup_or_default<int>("material_index", bke::AttrDomain::Face, 0);
  const VArraySpan sharp_faces = *attributes.lookup<bool>("sharp_face", bke::AttrDomain::Face);
  bke::mesh::CornerNormalSpaceArray spaces;
  const bool split = mesh.normals_domain() == bke::MeshNormalDomain::Corner;
  if (split) {
    const VArraySpan sharp_edges = *attributes.lookup<bool>("sharp_edge", bke::AttrDomain::Edge);
    Array<float3> normals(mesh.corners_num);
    bke::mesh::normals_calc_corners(mesh.vert_positions(), faces, verts, mesh.corner_edges(),
                                   mesh.vert_to_face_map(), mesh.face_normals_true(),
                                   sharp_edges, sharp_faces, {}, &spaces, normals);
  }
  const Span<int> groups = split ? spaces.corner_space_indices.as_span() : verts;
  Array<int> starts(split ? spaces.spaces.size() : mesh.verts_num, -1);
  Vector<int4> fans(mesh.corners_num, int4(-1));
  for (const int face : faces.index_range()) {
    if (std::clamp(materials[face], 0, slots - 1) != slot ||
        (!sharp_faces.is_empty() && sharp_faces[face])) {
      continue;
    }
    const IndexRange corners = faces[face];
    for (const int c : corners) {
      const int group = groups[c];
      if (group < 0) {
        continue;
      }
      const int prev = c == corners.first() ? corners.last() : c - 1;
      const int next = c == corners.last() ? corners.first() : c + 1;
      fans[c] = int4(group, next, prev, starts[group]);
      starts[group] = c;
    }
  }
  for (int4 &fan : fans) {
    if (fan.x >= 0) {
      fan.x = starts[fan.x];
    }
  }
  return fans;
}

}  // namespace blender::eevee
