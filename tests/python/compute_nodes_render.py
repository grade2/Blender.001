# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE Compute Nodes images versus CPU-materialized object references.

Run Blender with --background --factory-startup --python-exit-code 1 --python
this_file.py -- --backend opengl|vulkan [--test test_name]. The backend may also
be selected with Blender's --gpu-backend before --python. No test reads GPU
instance counts; complete rendered EXR buffers are compared to real objects.
"""

import argparse
import math
import os
import sys
import tempfile
import unittest

import bpy
from mathutils import Euler, Matrix, Vector


SIZE = 96


def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--backend', choices=('opengl', 'vulkan'))
    parser.add_argument('--test', action='append', default=[])
    argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    return parser.parse_args(argv)


class ComputeRenderTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)
        # Fail early and explicitly on the vertex-only baseline rather than testing a CPU fallback.
        bpy.data.node_groups.new('Compute Capability Probe', 'ComputeNodeTree')
        self.temp = tempfile.TemporaryDirectory(prefix='blender_compute_render_')
        self.addCleanup(self.temp.cleanup)
        scene = bpy.context.scene
        scene.render.engine = 'BLENDER_EEVEE'
        scene.render.resolution_x = scene.render.resolution_y = SIZE
        scene.render.resolution_percentage = 100
        scene.render.film_transparent = True
        scene.render.image_settings.file_format = 'OPEN_EXR'
        scene.render.image_settings.color_mode = 'RGBA'
        scene.render.image_settings.color_depth = '32'
        scene.view_settings.view_transform = 'Standard'
        camera_data = bpy.data.cameras.new('Compute Camera')
        camera = bpy.data.objects.new('Compute Camera', camera_data)
        scene.collection.objects.link(camera)
        camera.location = (0.0, 0.0, 8.0)
        camera_data.type = 'ORTHO'
        camera_data.ortho_scale = 8.0
        scene.camera = camera
        self.owners = []
        self.refs = []
        self.orange = self.emission('Orange', (0.8, 0.15, 0.04, 1.0))
        self.blue = self.emission('Blue', (0.03, 0.3, 0.8, 1.0))

    def emission(self, name, color):
        material = bpy.data.materials.new(name)
        nodes = material.node_tree.nodes
        nodes.clear()
        emission = nodes.new('ShaderNodeEmission')
        emission.inputs['Color'].default_value = color
        output = nodes.new('ShaderNodeOutputMaterial')
        material.node_tree.links.new(emission.outputs[0], output.inputs['Surface'])
        return material

    def mesh_object(self, name, vertices=None, faces=None):
        vertices = vertices or [(-0.3, -0.3, 0), (0.4, -0.3, 0), (0.2, 0.35, 0), (-0.3, 0.2, 0)]
        faces = faces or [(0, 1, 2, 3)]
        mesh = bpy.data.meshes.new(name + ' Mesh')
        mesh.from_pydata(vertices, [], faces)
        mesh.materials.append(self.orange)
        obj = bpy.data.objects.new(name, mesh)
        bpy.context.scene.collection.objects.link(obj)
        return obj

    def graph(self, owner):
        tree = bpy.data.node_groups.new(owner.name + ' Compute', 'ComputeNodeTree')
        owner.compute_node_tree = tree
        self.owners.append(owner)
        current = tree.nodes.new('ComputeNodeCurrentInstance')
        return tree, current.outputs['Instances']

    @staticmethod
    def output(tree, instances):
        node = tree.nodes.new('ComputeNodeOutput')
        tree.links.new(instances, node.inputs['Instances'])
        return node

    @staticmethod
    def duplicate(tree, instances, count):
        node = tree.nodes.new('ComputeNodeDuplicateInstances')
        node.inputs['Count'].default_value = count
        node.inputs['Capacity'].default_value = 64
        tree.links.new(instances, node.inputs['Instances'])
        return node

    @staticmethod
    def transform(tree, instances, translation=(0, 0, 0), rotation=(0, 0, 0), scale=(1, 1, 1)):
        node = tree.nodes.new('ComputeNodeTransformInstances')
        tree.links.new(instances, node.inputs['Instances'])
        node.inputs['Translation'].default_value = translation
        node.inputs['Rotation'].default_value = rotation
        node.inputs['Scale'].default_value = scale
        return node

    @staticmethod
    def trs(translation=(0, 0, 0), rotation=(0, 0, 0), scale=(1, 1, 1)):
        return Matrix.LocRotScale(Vector(translation), Euler(rotation, 'XYZ').to_quaternion(), Vector(scale))

    def reference(self, owner, local=Matrix.Identity(4), data=None):
        bpy.context.view_layer.update()
        ref = bpy.data.objects.new(owner.name + ' CPU Reference', data or owner.data)
        bpy.context.scene.collection.objects.link(ref)
        parent = bpy.data.objects.new(owner.name + ' CPU Transform', None)
        bpy.context.scene.collection.objects.link(parent)
        parent.matrix_world = owner.matrix_world.copy()
        ref.parent = parent
        ref.matrix_parent_inverse = Matrix.Identity(4)
        ref.matrix_basis = local
        bpy.context.view_layer.update()
        expected = owner.matrix_world @ local
        self.assertLess(max(abs(ref.matrix_world[c][r] - expected[c][r])
                            for c in range(4) for r in range(4)), 1e-5,
                        'CPU reference must preserve the exact seed/local transform product')
        ref.hide_render = True
        self.refs.append(ref)
        return ref

    @staticmethod
    def scaled_index(tree, output, factor, offset=0.0):
        scale = tree.nodes.new('ShaderNodeMath')
        scale.operation = 'MULTIPLY'
        scale.inputs[1].default_value = factor
        tree.links.new(output, scale.inputs[0])
        if offset:
            add = tree.nodes.new('ShaderNodeMath')
            add.operation = 'ADD'
            add.inputs[1].default_value = offset
            tree.links.new(scale.outputs[0], add.inputs[0])
            return add.outputs[0]
        return scale.outputs[0]

    def index_translation(self, tree, transform, step=1.0, offset=-1.0):
        index = tree.nodes.new('ComputeNodeIndex')
        combine = tree.nodes.new('ShaderNodeCombineXYZ')
        tree.links.new(self.scaled_index(tree, index.outputs['Copy Index'], step, offset), combine.inputs['X'])
        tree.links.new(combine.outputs['Vector'], transform.inputs['Translation'])

    def render(self, label):
        scene = bpy.context.scene
        scene.render.filepath = os.path.join(self.temp.name, label + '.exr')
        bpy.ops.render.render(write_still=True)
        image = bpy.data.images.load(scene.render.filepath, check_existing=False)
        try:
            pixels = list(image.pixels)
        finally:
            bpy.data.images.remove(image)
        self.assertEqual(len(pixels), SIZE * SIZE * 4)
        self.assertTrue(all(math.isfinite(x) for x in pixels))
        return pixels

    def compare_reference(self, tolerance=0.005, expect_visible=True):
        for obj in self.owners:
            obj.hide_render = False
        for obj in self.refs:
            obj.hide_render = True
        actual = self.render('gpu')
        for obj in self.owners:
            obj.hide_render = True
        for obj in self.refs:
            obj.hide_render = False
        reference = self.render('cpu')
        if expect_visible:
            self.assertGreater(sum(reference[3::4]), 20.0, 'CPU reference fixture must contain visible geometry')
        else:
            self.assertLess(sum(reference[3::4]), 0.01)
        maximum = max(abs(a - b) for a, b in zip(actual, reference))
        self.assertLess(maximum, tolerance, 'GPU compute instances differ from CPU objects')
        return actual, reference

    def duplication_case(self, count):
        owner = self.mesh_object('Duplicate Source')
        tree, current = self.graph(owner)
        duplicate = self.duplicate(tree, current, count)
        transform = self.transform(tree, duplicate.outputs['Copies'])
        self.index_translation(tree, transform, step=1.1, offset=-1.1)
        self.output(tree, transform.outputs['Instances'])
        for copy in range(count):
            self.reference(owner, self.trs((copy * 1.1 - 1.1, 0, 0)))
        self.compare_reference(expect_visible=count > 0)

    def test_duplicate_zero(self):
        self.duplication_case(0)

    def test_duplicate_one(self):
        self.duplication_case(1)

    def test_duplicate_n_independent_copy_index_transforms(self):
        self.duplication_case(4)

    def test_parallel_outputs_keep_original_and_transformed_copies(self):
        owner = self.mesh_object('Parallel Source')
        tree, current = self.graph(owner)
        duplicate = self.duplicate(tree, current, 2)
        transform = self.transform(tree, duplicate.outputs['Copies'])
        index = tree.nodes.new('ComputeNodeIndex')
        combine = tree.nodes.new('ShaderNodeCombineXYZ')
        combine.inputs['Y'].default_value = 1.3
        tree.links.new(self.scaled_index(tree, index.outputs['Copy Index'], 1.2, -0.6), combine.inputs['X'])
        tree.links.new(combine.outputs['Vector'], transform.inputs['Translation'])
        self.output(tree, duplicate.outputs['Original'])
        self.output(tree, transform.outputs['Instances'])
        self.reference(owner)
        self.reference(owner, self.trs((-0.6, 1.3, 0)))
        self.reference(owner, self.trs((0.6, 1.3, 0)))
        self.compare_reference()

    def test_nested_duplication_composes_transforms(self):
        owner = self.mesh_object('Nested Source')
        tree, current = self.graph(owner)
        first = self.duplicate(tree, current, 2)
        first_transform = self.transform(tree, first.outputs['Copies'])
        self.index_translation(tree, first_transform, step=1.4, offset=-0.7)
        second = self.duplicate(tree, first_transform.outputs['Instances'], 2)
        second_transform = self.transform(tree, second.outputs['Copies'])
        index = tree.nodes.new('ComputeNodeIndex')
        combine = tree.nodes.new('ShaderNodeCombineXYZ')
        tree.links.new(self.scaled_index(tree, index.outputs['Copy Index'], 1.4, -0.7), combine.inputs['Y'])
        tree.links.new(combine.outputs['Vector'], second_transform.inputs['Translation'])
        self.output(tree, second_transform.outputs['Instances'])
        for x in (-0.7, 0.7):
            for y in (-0.7, 0.7):
                self.reference(owner, self.trs((x, y, 0)))
        self.compare_reference()

    def test_negative_nonuniform_rotated_instance(self):
        owner = self.mesh_object('Mirrored Source')
        owner.rotation_euler = (0.1, 0.2, 0.25)
        owner.scale = (1.2, 0.8, 1.0)
        tree, current = self.graph(owner)
        transform = self.transform(tree, current, (0.8, 0.5, 0.0), (0.2, -0.15, 0.4), (-1.5, 0.6, 1.2))
        self.output(tree, transform.outputs['Instances'])
        self.reference(owner, self.trs((0.8, 0.5, 0), (0.2, -0.15, 0.4), (-1.5, 0.6, 1.2)))
        self.compare_reference()

    def test_material_batches_share_one_object_instance_stream(self):
        vertices = [(-0.5, -0.3, 0), (0, -0.3, 0), (0.5, -0.3, 0),
                    (-0.5, 0.3, 0), (0, 0.3, 0), (0.5, 0.3, 0)]
        owner = self.mesh_object('Two Materials', vertices, [(0, 1, 4, 3), (1, 2, 5, 4)])
        owner.data.materials.append(self.blue)
        owner.data.polygons[1].material_index = 1
        tree, current = self.graph(owner)
        duplicate = self.duplicate(tree, current, 3)
        transform = self.transform(tree, duplicate.outputs['Copies'])
        self.index_translation(tree, transform, 1.5, -1.5)
        self.output(tree, transform.outputs['Instances'])
        for x in (-1.5, 0, 1.5):
            self.reference(owner, self.trs((x, 0, 0)))
        actual, reference = self.compare_reference()
        self.assertGreater(max(reference[2::4]), 0.7)
        self.assertGreater(max(actual[0::4]), 0.7)

    def test_shared_mesh_objects_have_independent_compute_graphs(self):
        first = self.mesh_object('Shared A')
        second = bpy.data.objects.new('Shared B', first.data)
        bpy.context.scene.collection.objects.link(second)
        first.location.y = -1.0
        second.location.y = 1.0
        for owner, count, positions in ((first, 2, (-1.0, 0.0)), (second, 1, (1.0,))):
            tree, current = self.graph(owner)
            duplicate = self.duplicate(tree, current, count)
            transform = self.transform(tree, duplicate.outputs['Copies'])
            self.index_translation(tree, transform, 1.0, positions[0])
            self.output(tree, transform.outputs['Instances'])
            for x in positions:
                self.reference(owner, self.trs((x, 0, 0)))
        self.assertIs(first.data, second.data)
        self.assertNotEqual(first.compute_node_tree, second.compute_node_tree)
        self.compare_reference()

    def test_offscreen_source_instance_moves_into_view(self):
        owner = self.mesh_object('Offscreen Root')
        owner.location.x = -20.0
        tree, current = self.graph(owner)
        transform = self.transform(tree, current, translation=(20, 0, 0))
        self.output(tree, transform.outputs['Instances'])
        self.reference(owner, self.trs((20, 0, 0)))
        self.compare_reference()

    def test_explicit_geometry_lod_per_copy(self):
        owner = self.mesh_object('LOD Owner')
        high = self.mesh_object('LOD 0 Source')
        low = self.mesh_object('LOD 1 Source', [(-0.3, -0.3, 0), (0.4, -0.3, 0), (-0.3, 0.35, 0)], [(0, 1, 2)])
        high.hide_render = low.hide_render = True
        high.data.calc_loop_triangles()
        low.data.calc_loop_triangles()
        self.assertGreater(len(high.data.loop_triangles), len(low.data.loop_triangles))
        self.assertNotEqual(len(high.data.vertices), len(low.data.vertices))
        tree, current = self.graph(owner)
        duplicate = self.duplicate(tree, current, 2)
        transform = self.transform(tree, duplicate.outputs['Copies'])
        self.index_translation(tree, transform, 1.5, -0.75)
        source = tree.nodes.new('ComputeNodeLODSource')
        source.inputs['Object'].default_value = high
        source.inputs['LOD 1'].default_value = low
        select = tree.nodes.new('ComputeNodeSelectLOD')
        tree.links.new(transform.outputs['Instances'], select.inputs['Instances'])
        tree.links.new(source.outputs['Geometry'], select.inputs['Geometry'])
        index = tree.nodes.new('ComputeNodeIndex')
        tree.links.new(index.outputs['Copy Index'], select.inputs['LOD'])
        self.output(tree, select.outputs['Instances'])
        self.reference(owner, self.trs((-0.75, 0, 0)), high.data)
        self.reference(owner, self.trs((0.75, 0, 0)), low.data)
        self.compare_reference()

    def blended_emission(self, name, color, alpha=0.5):
        material = self.emission(name, color)
        material.surface_render_method = 'BLENDED'
        tree = material.node_tree
        emission = next(node for node in tree.nodes if node.bl_idname == 'ShaderNodeEmission')
        output = next(node for node in tree.nodes if node.bl_idname == 'ShaderNodeOutputMaterial')
        transparent = tree.nodes.new('ShaderNodeBsdfTransparent')
        mix = tree.nodes.new('ShaderNodeMixShader')
        mix.inputs[0].default_value = alpha
        tree.links.new(transparent.outputs[0], mix.inputs[1])
        tree.links.new(emission.outputs[0], mix.inputs[2])
        tree.links.new(mix.outputs[0], output.inputs['Surface'])
        return material

    def transparent_stack(self):
        vertices = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        red = self.blended_emission('Transparent Red', (1, 0, 0, 1))
        blue = self.blended_emission('Transparent Blue', (0, 0, 1, 1))
        green = self.blended_emission('Transparent Green', (0, 1, 0, 1))
        controls = []
        for name, material, depths in (('Red Copies', red, (-1.2, 0.4)),
                                       ('Blue Copies', blue, (-0.4, 1.2))):
            owner = self.mesh_object(name, vertices, [(0, 1, 2, 3)])
            owner.data.materials[0] = material
            tree, current = self.graph(owner)
            duplicate = self.duplicate(tree, current, 2)
            transform = self.transform(tree, duplicate.outputs['Copies'])
            index = tree.nodes.new('ComputeNodeIndex')
            scale = tree.nodes.new('ShaderNodeMath')
            scale.operation = 'MULTIPLY'
            scale.inputs[1].default_value = depths[1] - depths[0]
            tree.links.new(index.outputs['Copy Index'], scale.inputs[0])
            offset = tree.nodes.new('ShaderNodeMath')
            offset.operation = 'ADD'
            offset.inputs[1].default_value = depths[0]
            tree.links.new(scale.outputs[0], offset.inputs[0])
            combine = tree.nodes.new('ShaderNodeCombineXYZ')
            tree.links.new(offset.outputs[0], combine.inputs['Z'])
            tree.links.new(combine.outputs[0], transform.inputs['Translation'])
            self.output(tree, transform.outputs['Instances'])
            refs = [self.reference(owner, self.trs((0, 0, z))) for z in depths]
            controls.append((owner, scale.inputs[1], offset.inputs[1], depths, refs))
        ordinary = self.mesh_object('Ordinary Green Interleaved', vertices, [(0, 1, 2, 3)])
        ordinary.data.materials[0] = green
        return controls, ordinary

    def assert_center_alpha_blending(self, pixels):
        center = pixels[(SIZE // 2 * SIZE + SIZE // 2) * 4:][:4]
        # Five 50%-opaque surfaces must remain alpha blended, not replaced by opaque/OIT fallback.
        self.assertAlmostEqual(center[3], 1.0 - 0.5 ** 5, delta=0.005)
        self.assertGreater(center[0], 0.01)
        self.assertGreater(center[1], 0.01)
        self.assertGreater(center[2], 0.01)
        return center

    def test_blended_compute_and_ordinary_objects_sort_globally_after_depth_reversal(self):
        controls, _ordinary = self.transparent_stack()
        first, first_reference = self.compare_reference()
        first_center = self.assert_center_alpha_blending(first_reference)
        for owner, step, offset, depths, refs in controls:
            step.default_value *= -1.0
            offset.default_value *= -1.0
            for ref, depth in zip(refs, depths):
                ref.matrix_world = owner.matrix_world @ self.trs((0, 0, -depth))
        reversed_pixels, reversed_reference = self.compare_reference()
        second_center = self.assert_center_alpha_blending(reversed_reference)
        # The ordering change must alter the visible mixture. A symmetric/occluded fixture cannot pass.
        self.assertGreater(max(abs(a - b) for a, b in zip(first_center, second_center)), 0.1)
        self.assertGreater(max(abs(a - b) for a, b in zip(first, reversed_pixels)), 0.1)

    def test_blended_ordinary_object_crosses_compute_copy_depths(self):
        _controls, ordinary = self.transparent_stack()
        ordinary.location.z = 1.8
        front, front_reference = self.compare_reference()
        front_center = self.assert_center_alpha_blending(front_reference)
        ordinary.location.z = -1.8
        back, back_reference = self.compare_reference()
        back_center = self.assert_center_alpha_blending(back_reference)
        self.assertGreater(front_center[1] - back_center[1], 0.3,
                           'Moving green behind the compute copies must change its blend weight')
        self.assertGreater(max(abs(a - b) for a, b in zip(front, back)), 0.3)

    def test_deleted_copy_removes_previous_shadow(self):
        owner = self.mesh_object('Shadow Caster',
                                 [(-0.4, -0.4, 0), (0.4, -0.4, 0), (0.4, 0.4, 0), (-0.4, 0.4, 0)],
                                 [(0, 1, 2, 3)])
        owner.location.z = 1.0
        diffuse = bpy.data.materials.new('Diffuse Caster')
        shader = diffuse.node_tree.nodes.get('Principled BSDF')
        shader.inputs['Base Color'].default_value = (0.6, 0.1, 0.03, 1.0)
        owner.data.materials[0] = diffuse
        ground = self.mesh_object('Ground', [(-100, -100, 0), (100, -100, 0), (100, 100, 0), (-100, 100, 0)], [(0, 1, 2, 3)])
        ground_material = bpy.data.materials.new('Diffuse Receiver')
        ground.data.materials[0] = ground_material
        light_data = bpy.data.lights.new('Area', 'AREA')
        light_data.energy = 1500.0
        light_data.size = 0.1
        light_data.use_shadow_jitter = False
        light = bpy.data.objects.new('Area', light_data)
        bpy.context.scene.collection.objects.link(light)
        light.location = (-3, -4, 6)
        light.rotation_euler = (-light.location).to_track_quat('-Z', 'Y').to_euler()
        camera = bpy.context.scene.camera
        camera.location = (4, -6, 7)
        camera.rotation_euler = (Vector((0, 0, 0.3)) - camera.location).to_track_quat('-Z', 'Y').to_euler()
        tree, current = self.graph(owner)
        duplicate = self.duplicate(tree, current, 2)
        transform = self.transform(tree, duplicate.outputs['Copies'])
        self.index_translation(tree, transform, 1.5, -0.75)
        delete = tree.nodes.new('ComputeNodeDeleteInstances')
        delete.inputs['Selection'].default_value = False
        tree.links.new(transform.outputs['Instances'], delete.inputs['Instances'])
        self.output(tree, delete.outputs['Instances'])
        both = self.render('both_gpu_copies')
        light_data.use_shadow = False
        unshadowed = self.render('both_without_shadows')
        self.assertGreater(max(abs(a - b) for a, b in zip(both, unshadowed)), 0.03,
                           'Fixture must contain a measurable cast shadow')
        light_data.use_shadow = True
        index = tree.nodes.new('ComputeNodeIndex')
        greater = tree.nodes.new('ShaderNodeMath')
        greater.operation = 'GREATER_THAN'
        greater.inputs[1].default_value = 0.5
        tree.links.new(index.outputs['Copy Index'], greater.inputs[0])
        tree.links.new(greater.outputs[0], delete.inputs['Selection'])
        remaining = self.render('after_deletion')
        self.assertGreater(max(abs(a - b) for a, b in zip(both, remaining)), 0.05)
        self.reference(owner, self.trs((-0.75, 0, 0)))
        self.compare_reference(tolerance=0.02)


if __name__ == '__main__':
    args = arguments()
    if args.backend:
        bpy.context.preferences.system.gpu_backend = args.backend.upper()
    names = args.test or unittest.defaultTestLoader.getTestCaseNames(ComputeRenderTest)
    suite = unittest.TestSuite(ComputeRenderTest(name) for name in names)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    sys.exit(not result.wasSuccessful())
