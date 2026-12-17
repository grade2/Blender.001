/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>

#include "BKE_attribute.hh"
#include "BKE_mesh.hh"

namespace blender::eevee {

/** Track point correspondence and choose one stable face-corner per point and material slot. */
struct MaterialFrameBufferTopology {
  uint64_t fingerprint = 14695981039346656037ull;
  Vector<Vector<int>> slot_point_corners;
  Vector<int2> adjacency;
  Vector<int> neighbors;

  MaterialFrameBufferTopology(const Mesh &mesh, const int material_slots)
      : slot_point_corners(material_slots, Vector<int>(mesh.verts_num, -1))
  {
    const auto hash = [&](const int value) {
      fingerprint = (fingerprint ^ uint32_t(value)) * 1099511628211ull;
    };

    const OffsetIndices faces = mesh.faces();
    const Span<int> corner_verts = mesh.corner_verts();
    const VArray<int> material_indices = *mesh.attributes().lookup_or_default<int>(
        "material_index", bke::AttrDomain::Face, 0);
    hash(mesh.verts_num);
    hash(mesh.faces_num);
    hash(mesh.corners_num);
    hash(mesh.edges_num);
    Vector<Vector<int>> point_neighbors(mesh.verts_num);
    for (const int2 edge : mesh.edges()) {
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
      const int slot = std::clamp(material_indices[face], 0, material_slots - 1);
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
