# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Time a synchronized EEVEE viewport. Run each mode in a fresh Blender process.

blender -b --factory-startup --gpu-backend vulkan --python-exit-code 1 -P this_file.py -- current 512 40
Arguments: off|current|neighbors|deform|deform-off, grid side, frames, optional median budget (ms).
The deform cases move one vertex without changing topology.
Offscreen views have no previous-frame history. Use a normal rendered viewport for that case.
"""

import sys
import time

import bpy
import gpu
import numpy as np


mode, side, count, *budget = sys.argv[sys.argv.index("--") + 1:]
assert mode in {"off", "current", "neighbors", "deform", "deform-off"}
side, count = int(side), int(count)
bpy.ops.wm.read_factory_settings(use_empty=True)
gpu.init()
scene = bpy.context.scene
scene.render.engine = "BLENDER_EEVEE"
scene.eevee.taa_samples = 1
scene.eevee.use_raytracing = False
bpy.ops.mesh.primitive_grid_add(x_subdivisions=side - 1, y_subdivisions=side - 1, size=2)
mesh = bpy.context.object.data
mat = bpy.data.materials.new("Vertex Field Benchmark")
mesh.materials.append(mat)
nodes, links = mat.node_tree.nodes, mat.node_tree.links
nodes.clear()
out = nodes.new("ShaderNodeOutputMaterial")
emit = nodes.new("ShaderNodeEmission")
links.new(emit.outputs[0], out.inputs["Surface"])
if mode in {"off", "deform-off"}:
    emit.inputs["Color"].default_value = (0.375, 0.375, 0.375, 1.0)
else:
    writer = nodes.new("ShaderNodeSetFrameBuffer")
    writer.buffer_name = "field"
    writer.inputs["Value"].default_value = 0.375
    reader = nodes.new("ShaderNodeVertexFieldNeighborhood" if mode == "neighbors" else "ShaderNodeReadFrameBuffer")
    reader.buffer_name = writer.buffer_name
    reader.frame_source = "CURRENT"
    links.new(reader.outputs["Mean" if mode == "neighbors" else "Value"], emit.inputs["Color"])

bpy.ops.object.camera_add(location=(0, 0, 3))
scene.camera = camera = bpy.context.object
width, height = 960, 540
dg = bpy.context.evaluated_depsgraph_get()
view = camera.matrix_world.inverted()
projection = camera.calc_matrix_camera(dg, x=width, y=height)
area = next(a for a in bpy.context.screen.areas if a.type == "VIEW_3D")
region = next(r for r in area.regions if r.type == "WINDOW")
space = area.spaces.active
space.overlay.show_overlays = False
space.shading.type = "RENDERED"
buffer = gpu.types.GPUOffScreen(width, height, format="RGBA16F")
warmup = 10
times, samples = [], []
print(gpu.platform.backend_type_get(), gpu.platform.renderer_get(), len(mesh.vertices), len(mesh.loops), flush=True)
try:
    for frame in range(1, warmup + count + 1):
        start = time.perf_counter()
        if mode in {"deform", "deform-off"}:
            mesh.vertices[0].co.z = 0.01 * (frame % 2)
            mesh.update()
        scene.frame_set(frame)
        buffer.draw_view3d(scene, bpy.context.view_layer, space, region, view, projection, do_color_management=False)
        with buffer.bind():
            pixel = gpu.state.active_framebuffer_get().read_color(width // 2, height // 2, 1, 1, 4, 0, "FLOAT")
        elapsed = (time.perf_counter() - start) * 1000
        if frame > warmup:
            times.append(elapsed)
            samples.append(np.asarray(pixel).reshape(-1)[:3].copy())
finally:
    buffer.free()

p50, p95 = np.percentile(times, [50, 95])
print(f"BENCH {mode} {side} {count} median={p50:.3f}ms p95={p95:.3f}ms RGB={samples[-1]}", flush=True)
np.testing.assert_allclose(samples, 0.375, atol=0.002)
if budget:
    assert p50 <= float(budget[0]), f"{mode}: median {p50:.3f} ms exceeds {budget[0]} ms"
