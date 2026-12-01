# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Pixel regressions for the actual EEVEE vertex-graph execution path.

Run with --background --factory-startup --python and --python-exit-code 1.
EXR round trips expose scene-linear pixels even in background mode, where the
Render Result image does not consistently expose a populated Python buffer.
"""

import bpy
import os
import tempfile
import unittest


class VertexRenderTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)
        self.temp_dir = tempfile.TemporaryDirectory(prefix='blender_vertex_nodes_')
        scene = bpy.context.scene
        scene.render.engine = 'BLENDER_EEVEE'
        scene.render.resolution_x = 64
        scene.render.resolution_y = 64
        scene.render.resolution_percentage = 100
        scene.render.image_settings.file_format = 'OPEN_EXR'
        scene.render.image_settings.color_mode = 'RGBA'
        scene.render.image_settings.color_depth = '32'
        scene.render.film_transparent = True
        scene.view_settings.view_transform = 'Standard'
        bpy.ops.object.camera_add(location=(0.0, 0.0, 5.0))
        scene.camera = bpy.context.object
        scene.camera.data.type = 'ORTHO'
        scene.camera.data.ortho_scale = 4.0
        bpy.ops.mesh.primitive_plane_add(size=1.0)
        self.obj = bpy.context.object
        self.material = bpy.data.materials.new('Vertex Test')
        self.material.use_nodes = True
        self.material.max_vertex_displacement = 2.0
        nodes = self.material.node_tree.nodes
        nodes.clear()
        self.emission = nodes.new('ShaderNodeEmission')
        self.emission.inputs['Color'].default_value = (0.8, 0.2, 0.05, 1.0)
        output = nodes.new('ShaderNodeOutputMaterial')
        self.material.node_tree.links.new(self.emission.outputs[0], output.inputs['Surface'])
        self.obj.data.materials.append(self.material)

    def tearDown(self):
        self.temp_dir.cleanup()

    def render_pixels(self):
        scene = bpy.context.scene
        scene.render.filepath = os.path.join(self.temp_dir.name, 'result.exr')
        bpy.ops.render.render(write_still=True)
        image = bpy.data.images.load(scene.render.filepath, check_existing=False)
        try:
            pixels = list(image.pixels)
        finally:
            bpy.data.images.remove(image)
        self.assertEqual(len(pixels), 64 * 64 * 4)
        return pixels

    def assert_pixels_close(self, actual, reference):
        self.assertEqual(len(actual), len(reference))
        self.assertLess(max(abs(a - b) for a, b in zip(actual, reference)), 0.005)

    def vertex_graph(self):
        tree = bpy.data.node_groups.new('Vertex Test Graph', 'VertexNodeTree')
        self.material.vertex_node_tree = tree
        return tree, tree.nodes.new('VertexNodeInput'), tree.nodes.new('VertexNodeOutput')

    @staticmethod
    def constant_vector(tree, value):
        node = tree.nodes.new('ShaderNodeCombineXYZ')
        for socket, component in zip(node.inputs, value):
            socket.default_value = component
        return node.outputs['Vector']

    def emit_vector(self, socket):
        tree = self.material.node_tree
        scale = tree.nodes.new('ShaderNodeVectorMath')
        scale.operation = 'SCALE'
        scale.inputs['Scale'].default_value = 0.5
        tree.links.new(socket, scale.inputs[0])
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        add.inputs[1].default_value = (0.5, 0.5, 0.5)
        tree.links.new(scale.outputs['Vector'], add.inputs[0])
        tree.links.new(add.outputs['Vector'], self.emission.inputs['Color'])

    def emit_normal_map(self, color, uv_map=''):
        node = self.material.node_tree.nodes.new('ShaderNodeNormalMap')
        node.uv_map = uv_map
        node.inputs['Color'].default_value = (*color, 1.0)
        self.emit_vector(node.outputs['Normal'])

    def assert_center_vector(self, pixels, expected):
        center = pixels[(32 * 64 + 32) * 4:(32 * 64 + 32) * 4 + 4]
        self.assertGreater(center[3], 0.99)
        for actual, component in zip(center[:3], expected):
            self.assertAlmostEqual(actual, component * 0.5 + 0.5, delta=0.005)

    def test_position_translation_matches_cpu_geometry(self):
        self.obj.location.x = 0.75
        reference = self.render_pixels()
        self.obj.location.x = 0.0
        tree, vertex_input, vertex_output = self.vertex_graph()
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        add.inputs[1].default_value = (0.75, 0.0, 0.0)
        tree.links.new(vertex_input.outputs['Position'], add.inputs[0])
        tree.links.new(add.outputs['Vector'], vertex_output.inputs['Position'])
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_invalid_graphs_use_error_material(self):
        for invalid in ('EMPTY', 'MULTIPLE_OUTPUTS', 'MISSING_IMAGE'):
            with self.subTest(invalid=invalid):
                tree, _, output = self.vertex_graph()
                if invalid == 'EMPTY':
                    tree.nodes.clear()
                elif invalid == 'MULTIPLE_OUTPUTS':
                    tree.nodes.new('VertexNodeOutput')
                else:
                    texture = tree.nodes.new('VertexNodeTextureSampleLOD')
                    tree.links.new(texture.outputs['Color'], output.inputs['Position'])
                pixels = self.render_pixels()
                center = pixels[(32 * 64 + 32) * 4:(32 * 64 + 32) * 4 + 4]
                for actual, expected in zip(center, (1.0, 0.0, 1.0, 1.0)):
                    self.assertAlmostEqual(actual, expected, delta=0.005)

    def test_named_attribute_translates_geometry(self):
        self.obj.location.x = 0.75
        reference = self.render_pixels()
        self.obj.location.x = 0.0
        attribute = self.obj.data.attributes.new('deform_offset', 'FLOAT_VECTOR', 'POINT')
        for value in attribute.data:
            value.vector = (0.75, 0.0, 0.0)
        self.obj.data.update()
        tree, vertex_input, output = self.vertex_graph()
        named = tree.nodes.new('VertexNodeAttribute')
        named.attribute_name = 'deform_offset'
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        tree.links.new(vertex_input.outputs['Position'], add.inputs[0])
        tree.links.new(named.outputs['Vector'], add.inputs[1])
        tree.links.new(add.outputs['Vector'], output.inputs['Position'])
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_uv_map_translates_geometry(self):
        mesh = self.obj.data
        original = [tuple(vertex.co) for vertex in mesh.vertices]
        uv_layer = mesh.uv_layers.new(name='Vertex Offset UV')
        for loop in mesh.loops:
            x, y, _ = original[loop.vertex_index]
            uv_layer.data[loop.index].uv = (0.5 * (x + 0.5) + 0.25,
                                             0.25 * (y + 0.5) - 0.125)
        # Keep the original UV active so ignoring the explicit layer name cannot pass.
        mesh.uv_layers.active_index = 0
        for vertex, (x, y, z) in zip(mesh.vertices, original):
            vertex.co = (1.5 * x + 0.5, 1.25 * y, z)
        mesh.update()
        reference = self.render_pixels()
        self.assertGreater(sum(reference[3::4]), 100.0)
        for vertex, position in zip(mesh.vertices, original):
            vertex.co = position
        mesh.update()
        tree, vertex_input, output = self.vertex_graph()
        uv_map = tree.nodes.new('VertexNodeUVMap')
        uv_map.uv_map = 'Vertex Offset UV'
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        tree.links.new(vertex_input.outputs['Position'], add.inputs[0])
        tree.links.new(uv_map.outputs['UV'], add.inputs[1])
        tree.links.new(add.outputs['Vector'], output.inputs['Position'])
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_unconnected_channels_inherit_mesh_values(self):
        reference = self.render_pixels()
        self.vertex_graph()
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_folded_constant_position_is_connected(self):
        reference = self.render_pixels()
        self.assertGreater(sum(reference[3::4]), 100.0)
        tree, _, output = self.vertex_graph()
        tree.links.new(self.constant_vector(tree, (0.0, 0.0, 0.0)), output.inputs['Position'])
        actual = self.render_pixels()
        self.assertLess(sum(actual[3::4]), 0.01)

    def test_folded_constant_normal_reaches_surface(self):
        geometry = self.material.node_tree.nodes.new('ShaderNodeNewGeometry')
        self.emit_vector(geometry.outputs['Normal'])
        tree, _, output = self.vertex_graph()
        tree.links.new(self.constant_vector(tree, (0.0, 1.0, 0.0)), output.inputs['Normal'])
        self.assert_center_vector(self.render_pixels(), (0.0, 1.0, 0.0))

    def test_folded_constant_tangent_reaches_normal_map(self):
        self.emit_normal_map((1.0, 0.5, 0.5))
        tree, _, output = self.vertex_graph()
        tree.links.new(self.constant_vector(tree, (0.0, 1.0, 0.0)), output.inputs['Tangent'])
        self.assert_center_vector(self.render_pixels(), (0.0, 1.0, 0.0))

    def test_grouped_constant_handedness_reaches_normal_map(self):
        self.emit_normal_map((0.5, 1.0, 0.5))
        tree, _, output = self.vertex_graph()
        child = bpy.data.node_groups.new('Handedness Constant', 'VertexNodeTree')
        child.interface.new_socket(name='Sign', in_out='OUTPUT', socket_type='NodeSocketFloat')
        value = child.nodes.new('ShaderNodeValue')
        value.outputs[0].default_value = -1.0
        group_output = child.nodes.new('NodeGroupOutput')
        child.links.new(value.outputs[0], group_output.inputs['Sign'])
        group = tree.nodes.new('VertexNodeGroup')
        group.node_tree = child
        tree.links.new(group.outputs['Sign'], output.inputs['Handedness'])
        self.assert_center_vector(self.render_pixels(), (0.0, -1.0, 0.0))

    def test_degenerate_basis_gets_orthogonal_tangent(self):
        self.emit_normal_map((1.0, 0.5, 0.5))
        tree, _, output = self.vertex_graph()
        vector = self.constant_vector(tree, (1.0, 0.0, 0.0))
        tree.links.new(vector, output.inputs['Normal'])
        tree.links.new(vector, output.inputs['Tangent'])
        self.assert_center_vector(self.render_pixels(), (0.0, 1.0, 0.0))

    def test_negative_nonuniform_scale_applies_sign_once(self):
        self.obj.scale = (-2.0, 1.5, 0.5)
        self.emit_normal_map((0.5, 1.0, 0.5))
        reference = self.render_pixels()
        self.vertex_graph()
        actual = self.render_pixels()
        self.assert_pixels_close(actual, reference)
        self.assert_center_vector(actual, (0.0, 1.0, 0.0))

    def test_oblique_basis_under_rotated_negative_nonuniform_scale(self):
        from mathutils import Vector

        self.obj.scale = (-2.0, 1.5, 0.5)
        self.obj.rotation_euler = (0.25, 0.1, 0.4)
        bpy.context.view_layer.update()
        tree, _, output = self.vertex_graph()
        normal = Vector((1.0, 1.0, 1.0)).normalized()
        tangent = Vector((1.0, -1.0, 0.0)).normalized()
        tree.links.new(self.constant_vector(tree, normal), output.inputs['Normal'])
        tree.links.new(self.constant_vector(tree, tangent), output.inputs['Tangent'])
        transform = self.obj.matrix_world.to_3x3()
        world_normal = (transform.inverted().transposed() @ normal).normalized()
        world_tangent = transform @ tangent
        world_tangent = (world_tangent - world_normal * world_normal.dot(world_tangent)).normalized()
        world_bitangent = -world_normal.cross(world_tangent)
        for color, expected in (
            ((1.0, 0.5, 0.5), world_tangent),
            ((0.5, 1.0, 0.5), world_bitangent),
            ((0.5, 0.5, 1.0), world_normal),
        ):
            with self.subTest(color=color):
                self.emit_normal_map(color)
                self.assert_center_vector(self.render_pixels(), expected)

    def test_mirrored_uv_handedness_matches_original_path(self):
        for item in self.obj.data.uv_layers.active.data:
            item.uv.x = 1.0 - item.uv.x
        self.obj.data.update()
        self.emit_normal_map((0.5, 1.0, 0.5))
        reference = self.render_pixels()
        self.vertex_graph()
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_selected_named_uv_tangent_matches_normal_map(self):
        uv_layer = self.obj.data.uv_layers.new(name='Rotated UV')
        for item in uv_layer.data:
            u, v = item.uv
            item.uv = (v, 1.0 - u)
        self.emit_normal_map((1.0, 0.5, 0.5), uv_map='Rotated UV')
        reference = self.render_pixels()
        tree, _, output = self.vertex_graph()
        output.uv_map = 'Rotated UV'
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_analytic_bend_matches_cpu_geometry_and_normals(self):
        import math

        bpy.data.objects.remove(self.obj, do_unlink=True)
        bpy.ops.mesh.primitive_grid_add(x_subdivisions=33, y_subdivisions=9, size=1.0)
        self.obj = bpy.context.object
        self.obj.data.materials.append(self.material)
        mesh = self.obj.data
        for polygon in mesh.polygons:
            polygon.use_smooth = True
        original = [tuple(vertex.co) for vertex in mesh.vertices]
        curvature = 0.65
        normals = []
        for vertex in mesh.vertices:
            x, y, _ = vertex.co
            angle = curvature * x
            vertex.co = (math.sin(angle) / curvature, y, (1.0 - math.cos(angle)) / curvature)
            normals.append((-math.sin(angle), 0.0, math.cos(angle)))
        mesh.normals_split_custom_set_from_vertices(normals)
        mesh.update()
        geometry = self.material.node_tree.nodes.new('ShaderNodeNewGeometry')
        self.emit_vector(geometry.outputs['Normal'])
        reference = self.render_pixels()
        for vertex, position in zip(mesh.vertices, original):
            vertex.co = position
        mesh.normals_split_custom_set_from_vertices([(0.0, 0.0, 1.0)] * len(mesh.vertices))
        mesh.update()
        tree, vertex_input, output = self.vertex_graph()
        separate = tree.nodes.new('ShaderNodeSeparateXYZ')
        tree.links.new(vertex_input.outputs['Position'], separate.inputs[0])

        def math_node(operation, first, second=None):
            node = tree.nodes.new('ShaderNodeMath')
            node.operation = operation
            for index, value in enumerate((first, second)):
                if value is None:
                    continue
                if isinstance(value, (int, float)):
                    node.inputs[index].default_value = value
                else:
                    tree.links.new(value, node.inputs[index])
            return node.outputs[0]

        def vector_node(x, y, z):
            node = tree.nodes.new('ShaderNodeCombineXYZ')
            for index, value in enumerate((x, y, z)):
                if isinstance(value, (int, float)):
                    node.inputs[index].default_value = value
                else:
                    tree.links.new(value, node.inputs[index])
            return node.outputs[0]

        angle = math_node('MULTIPLY', separate.outputs['X'], curvature)
        sine = math_node('SINE', angle)
        cosine = math_node('COSINE', angle)
        position = vector_node(math_node('DIVIDE', sine, curvature), separate.outputs['Y'],
                               math_node('DIVIDE', math_node('SUBTRACT', 1.0, cosine), curvature))
        normal = vector_node(math_node('MULTIPLY', sine, -1.0), 0.0, cosine)
        tangent = vector_node(cosine, 0.0, sine)
        tree.links.new(position, output.inputs['Position'])
        tree.links.new(normal, output.inputs['Normal'])
        tree.links.new(tangent, output.inputs['Tangent'])
        self.assert_pixels_close(self.render_pixels(), reference)

    def test_explicit_lod_texture_changes_position(self):
        self.obj.location.x = 0.75
        reference = self.render_pixels()
        self.obj.location.x = 0.0
        tree, vertex_input, output = self.vertex_graph()
        image = bpy.data.images.new('Static Vertex Sample', width=2, height=2, float_buffer=True)
        image.pixels[:] = [0.75, 0.0, 0.0, 1.0] * 4
        sample = tree.nodes.new('VertexNodeTextureSampleLOD')
        sample.image = image
        sample.inputs['LOD'].default_value = 0.0
        add = tree.nodes.new('ShaderNodeVectorMath')
        add.operation = 'ADD'
        tree.links.new(vertex_input.outputs['Position'], add.inputs[0])
        tree.links.new(sample.outputs['Color'], add.inputs[1])
        tree.links.new(add.outputs['Vector'], output.inputs['Position'])
        self.assert_pixels_close(self.render_pixels(), reference)


if __name__ == '__main__':
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(VertexRenderTest)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful():
        raise SystemExit(1)
