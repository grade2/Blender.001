/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <bit>
#include <memory>

#include "BLI_array.hh"
#include "BLI_vector.hh"
#include "GPU_storage_buffer.hh"
#include "draw_shape_tangent.hh"

namespace blender::eevee {

/** Static UV derivatives and smooth fans, independent of animated positions. */
class ShapeTangentCache {
  std::unique_ptr<gpu::StorageBuf, decltype(&GPU_storagebuf_free)> buffer_{nullptr, GPU_storagebuf_free};
  Vector<float2> uv_;
  Vector<int> edges_, vertices_;
  bool smooth_ = false;

 public:
  gpu::StorageBuf *ensure(const Mesh &mesh, const bool smooth)
  {
    const auto attr = mesh.attributes().lookup<float2>(mesh.default_uv_map_name(),
                                                       bke::AttrDomain::Corner);
    BLI_assert(attr && attr.varray.is_span());
    const Span<float2> uv = attr.varray.get_internal_span();
    const Span<int> edges = mesh.corner_edges();
    if (buffer_ && mesh.corner_verts() == vertices_.as_span() && smooth == smooth_ && uv == uv_.as_span() &&
        edges == edges_.as_span())
    {
      return buffer_.get();
    }
    smooth_ = smooth;
    uv_ = Vector<float2>(uv);
    edges_ = Vector<int>(edges);
    const Span<int> verts = mesh.corner_verts();
    vertices_ = Vector<int>(verts);
    Array<int> parent(uv.size());
    Array<int> opposite(mesh.edges_num, -1);
    Array<uint4> data(uv.size());
    auto root = [&](int i) {
      while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
      }
      return i;
    };
    const auto next = [](const int c) { return c % 3 == 2 ? c - 2 : c + 1; };
    for (const int c : uv.index_range()) {
      parent[c] = c;
      const int b = next(c), a = next(b);
      const float sign = draw::shape_uv_area(uv, c - c % 3) > 0 ? 1.0f : -1.0f;
      data[c] = uint4(std::bit_cast<uint>(sign * (uv[a].y - uv[c].y)),
                      std::bit_cast<uint>(sign * (uv[c].y - uv[b].y)),
                      0u, 0u);
    }
    /* Connect both endpoints only across a continuous, consistently oriented UV edge. */
    if (smooth) {
      for (const int c : uv.index_range()) {
        int &other = opposite[edges[c]];
        if (other == -1) {
          other = c;
          continue;
        }
        const int d = other;
        other = -2;
        if (d < 0 || verts[c] != verts[next(d)] || verts[next(c)] != verts[d] ||
            uv[c] != uv[next(d)] || uv[next(c)] != uv[d] ||
            (draw::shape_uv_area(uv, c - c % 3) > 0) != (draw::shape_uv_area(uv, d - d % 3) > 0))
        {
          continue;
        }
        parent[root(c)] = root(next(d));
        parent[root(next(c))] = root(d);
      }
    }
    for (const int c : uv.index_range()) {
      data[c].z = uint(root(c));
    }
    buffer_.reset(GPU_storagebuf_create_ex(data.size() * sizeof(uint4), data.data(),
                                           GPU_USAGE_STATIC, "Shape tangent fans"));
    return buffer_.get();
  }
};

}  // namespace blender::eevee
