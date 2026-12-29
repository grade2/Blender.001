# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Run with blender -b --factory-startup --python-exit-code 1 -P this_file [-- --benchmark]."""

import sys
from statistics import median
from time import perf_counter

import bpy
import numpy as np


def make_mesh(count):
    # Each tile has two triangles sharing a diagonal. Compare with a single, uncached tile.
    mesh = bpy.data.meshes.new("Tangent tiles")
    faces = [(i, i + 1, i + 2) for i in range(0, 6 * count, 3)]
    mesh.from_pydata([(0, 0, 0)] * (6 * count), [], faces)
    mesh.uv_layers.new(name="UV")
    return mesh


def change(mesh, state):
    count = len(mesh.polygons) // 2
    z = 0.5 if state == "bend" else 0.25
    verts = [(0, 0, 0), (1, 0, z), (1, 1, 0), (0, 0, 0), (1, 1, 0), (0, 1, z)]
    uv = [[0, 0], [1, 0], [1, 1], [0, 0], [1, 1], [0.25, 1]]
    if state == "mirror":
        uv[5] = [1, 0]
    elif state == "split_uv":
        uv[3] = [0.125, 0]
    elif state == "stretch_uv":
        uv[5] = [0.25, 0.5]
    elif state == "zero_uv":
        uv[5] = [0.5, 0.5]
    elif state == "split_pos":
        verts[3] = (0.125, 0, 0)
    elif state == "degenerate":
        verts[5] = verts[4]
    pos = np.tile(np.array(verts, np.float32), (count, 1, 1))
    pos[:, :, 0] += 2 * np.arange(count)[:, None]
    mesh.vertices.foreach_set("co", pos.ravel())
    mesh.uv_layers[0].data.foreach_set("uv", np.tile(np.array(uv, np.float32), (count, 1)).ravel())
    mesh.update()
    normals = [(0, 0, 1)] * 3 + ([(0, 0.6, 0.8)] * 3 if state == "sharp" else [(0, 0, 1)] * 3)
    mesh.normals_split_custom_set(normals * count)
    mesh.update()


def read_tangents(mesh):
    mesh.calc_tangents(uvmap="UV")
    t = np.empty((len(mesh.loops), 3), np.float32)
    s = np.empty(len(mesh.loops), np.float32)
    mesh.loops.foreach_get("tangent", t.ravel())
    mesh.loops.foreach_get("bitangent_sign", s)
    mesh.free_tangents()
    return np.column_stack((t, s)).reshape(-1, 6, 4)


def verify():
    small = make_mesh(1)
    large = make_mesh(6000)
    for state in ("base", "bend", "base", "sharp", "split_pos", "base", "mirror",
                  "zero_uv", "split_uv", "stretch_uv", "degenerate", "base"):
        change(small, state)
        change(large, state)
        reference = np.broadcast_to(read_tangents(small), (6000, 6, 4))
        for _ in range(2):
            np.testing.assert_allclose(read_tangents(large), reference, atol=2e-5, err_msg=state)

    # Only the last corner changes. Its triangle keeps the same UV orientation and welds.
    large.uv_layers[0].data[-1].uv = (0.25, 0.5)
    large.update()
    change(small, "stretch_uv")
    expected = reference.copy()
    expected[-1] = read_tangents(small)[0]
    assert np.max(np.abs(expected[-1] - reference[-1])) > 0.01
    np.testing.assert_allclose(read_tangents(large), expected, atol=2e-5)
    print("Triangle tangent comparison passed", flush=True)


def benchmark():
    mesh = make_mesh(24000)
    change(mesh, "base")
    times = [[], []]
    for i in range(14):
        mesh.vertices[1].co.z = 0.125 * (i + 1)
        mesh.update()
        _ = mesh.corner_normals[0].vector
        for batch in times:
            t = perf_counter()
            mesh.calc_tangents(uvmap="UV")
            batch.append(1000 * (perf_counter() - t))
            mesh.free_tangents()
    moving, unchanged = (median(batch[2:]) for batch in times)
    print(f"Position change: {moving:.3f} ms, identical: {unchanged:.3f} ms", flush=True)
    assert unchanged < moving * 0.6, "unchanged inputs still incur a full tangent rebuild"


if __name__ == "__main__":
    verify()
    if "--benchmark" in sys.argv:
        benchmark()
