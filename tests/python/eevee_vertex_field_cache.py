# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check field cache invalidation across redraws of one persistent offscreen viewport."""

import bpy
import gpu
import numpy as np


bpy.ops.wm.read_factory_settings(use_empty=True)
gpu.init()
scene = bpy.context.scene
scene.render.engine = "BLENDER_EEVEE"
scene.eevee.taa_samples = 1
scene.eevee.use_raytracing = False
mesh = bpy.data.meshes.new("Two quads")
obj = bpy.data.objects.new(mesh.name, mesh)
scene.collection.objects.link(obj)
verts = [(-1, -0.5, 0), (0, -0.5, 0), (0, 0.5, 0), (-1, 0.5, 0),
         (0, -0.5, 0), (1, -0.5, 0), (1, 0.5, 0), (0, 0.5, 0)]
faces = [(0, 1, 2, 3), (4, 5, 6, 7)]
mesh.from_pydata(verts, [], faces)
for value in (0.25, 0.75):
    mat = bpy.data.materials.new("Indexed field")
    mesh.materials.append(mat)
    nodes, links = mat.node_tree.nodes, mat.node_tree.links
    nodes.clear()
    writer = nodes.new("ShaderNodeSetFrameBuffer")
    writer.buffer_name = "test"
    writer.inputs["Value"].default_value = value
    reader = nodes.new("ShaderNodeReadFrameBuffer")
    reader.buffer_name = writer.buffer_name
    reader.frame_source = "CURRENT"
    reader.address_mode = "INDEX"
    reader.inputs["Index"].default_value = 0
    reader.inputs["Initial Value"].default_value = 0.125
    emit = nodes.new("ShaderNodeEmission")
    links.new(reader.outputs["Value"], emit.inputs["Color"])
    links.new(emit.outputs[0], nodes.new("ShaderNodeOutputMaterial").inputs["Surface"])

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


def check(frame, slots, expected):
    for polygon, slot in zip(mesh.polygons, slots):
        polygon.material_index = slot
    mesh.update()
    scene.frame_set(frame)
    buffer.draw_view3d(scene, bpy.context.view_layer, space, region, view, projection, do_color_management=False)
    with buffer.bind():
        fb = gpu.state.active_framebuffer_get()
        samples = [np.asarray(fb.read_color(x, height // 2, 1, 1, 4, 0, "FLOAT")).ravel()[0]
                   for x in (width // 4, 3 * width // 4)]
    np.testing.assert_allclose(samples, expected, atol=0.002, err_msg=f"Frame {frame}")


try:
    # Only the left quad owns vertex 0. Its value follows its material slot.
    check(1, (0, 1), (0.25, 0.125))
    check(2, (0, 1), (0.25, 0.125))
    check(3, (1, 0), (0.75, 0.125))
    mesh.clear_geometry()
    mesh.from_pydata(verts, [], faces[::-1])
    # Face order changed but counts and face-to-material indices stayed the same.
    check(4, (1, 0), (0.25, 0.125))
    check(5, (1, 0), (0.25, 0.125))
finally:
    buffer.free()
