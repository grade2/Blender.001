# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE vertex deformation in shadows, depth, bounds and subsequent renders."""

import os
import sys
import unittest

import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vertex_nodes_render import VertexRenderTest


class VertexPassTest(unittest.TestCase):
    # Reuse the render fixture without inheriting and rerunning its channel tests.
    setUp = VertexRenderTest.setUp
    tearDown = VertexRenderTest.tearDown
    render_pixels = VertexRenderTest.render_pixels
    assert_pixels_close = VertexRenderTest.assert_pixels_close
    vertex_graph = VertexRenderTest.vertex_graph

    def translation_graph(self, offset):
        tree, vertex_input, output = self.vertex_graph()
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        add.inputs[1].default_value = offset
        tree.links.new(vertex_input.outputs['Position'], add.inputs[0])
        tree.links.new(add.outputs['Vector'], output.inputs['Position'])
        return add.inputs[1]

    def test_translation_matches_cpu_shadow_and_depth(self):
        bpy.data.objects.remove(self.obj, do_unlink=True)
        bpy.ops.mesh.primitive_cube_add(size=1.0, location=(0.0, 0.0, 0.65))
        self.obj = bpy.context.object
        self.obj.data.materials.append(self.material)
        nodes = self.material.node_tree.nodes
        nodes.clear()
        diffuse = nodes.new('ShaderNodeBsdfDiffuse')
        diffuse.inputs['Color'].default_value = (0.6, 0.2, 0.08, 1.0)
        output = nodes.new('ShaderNodeOutputMaterial')
        self.material.node_tree.links.new(diffuse.outputs['BSDF'], output.inputs['Surface'])

        bpy.ops.mesh.primitive_plane_add(size=200.0)
        ground = bpy.context.object
        ground_material = bpy.data.materials.new('Shadow Receiver')
        ground_material.use_nodes = True
        ground_material.node_tree.nodes['Principled BSDF'].inputs['Base Color'].default_value = (
            0.7, 0.7, 0.7, 1.0)
        ground.data.materials.append(ground_material)
        bpy.ops.object.light_add(type='AREA', location=(-3.0, -4.0, 6.0))
        light = bpy.context.object
        light_direction = Vector((0.0, 0.0, 0.0)) - light.location
        light.rotation_euler = light_direction.to_track_quat('-Z', 'Y').to_euler()
        light.data.energy = 1200.0
        light.data.size = 0.1
        light.data.use_shadow_jitter = False
        camera = bpy.context.scene.camera
        camera.location = (4.0, -6.0, 5.0)
        camera_direction = Vector((0.5, 0.0, 0.4)) - camera.location
        camera.rotation_euler = camera_direction.to_track_quat('-Z', 'Y').to_euler()
        camera.data.ortho_scale = 4.5

        self.obj.location.x = 0.75
        reference = self.render_pixels()
        light.data.use_shadow = False
        no_shadow = self.render_pixels()
        self.assertGreater(max(abs(a - b) for a, b in zip(reference, no_shadow)), 0.05)
        light.data.use_shadow = True
        self.obj.location.x = 0.0
        self.translation_graph((0.75, 0.0, 0.0))
        actual = self.render_pixels()
        self.assertEqual(len(actual), len(reference))
        self.assertLess(max(abs(a - b) for a, b in zip(actual, reference)), 0.02)

    def test_inflated_bounds_keep_displaced_geometry_visible(self):
        reference = self.render_pixels()
        self.assertGreater(sum(reference[3::4]), 100.0)
        for vertex in self.obj.data.vertices:
            vertex.co.x -= 10.0
        self.obj.data.update()
        self.material.max_vertex_displacement = 12.0
        self.translation_graph((10.0, 0.0, 0.0))
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_socket_edit_invalidates_cached_vertex_material(self):
        self.obj.location.x = 0.75
        positive_reference = self.render_pixels()
        self.obj.location.x = -0.5
        negative_reference = self.render_pixels()
        self.assertGreater(max(abs(a - b) for a, b in zip(positive_reference, negative_reference)), 0.5)
        self.obj.location.x = 0.0
        offset = self.translation_graph((0.75, 0.0, 0.0))
        self.assert_pixels_close(self.render_pixels(), positive_reference)
        offset.default_value = (-0.5, 0.0, 0.0)
        self.assert_pixels_close(self.render_pixels(), negative_reference)


if __name__ == '__main__':
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(VertexPassTest)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful():
        raise SystemExit(1)
