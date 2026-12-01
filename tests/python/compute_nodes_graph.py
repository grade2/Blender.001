# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compute graph contracts. Run with Blender --background --factory-startup --python."""
import unittest
import tempfile
from pathlib import Path
import bpy


class ComputeGraphTest(unittest.TestCase):
    def setUp(self):
        self.tree = bpy.data.node_groups.new('ComputeGraphRegression', 'ComputeNodeTree')

    def tearDown(self):
        bpy.data.node_groups.remove(self.tree)

    def test_duplicate_has_separate_typed_original_and_copies(self):
        source = self.tree.nodes.new('ComputeNodeCurrentInstance')
        duplicate = self.tree.nodes.new('ComputeNodeDuplicateInstances')
        output = self.tree.nodes.new('ComputeNodeOutput')
        self.assertEqual(source.outputs['Instances'].bl_idname, 'NodeSocketComputeInstances')
        self.assertEqual(duplicate.outputs['Original'].bl_idname, 'NodeSocketComputeInstances')
        self.assertEqual(duplicate.outputs['Copies'].bl_idname, 'NodeSocketComputeInstances')
        self.tree.links.new(source.outputs['Instances'], duplicate.inputs['Instances'])
        self.tree.links.new(duplicate.outputs['Original'], output.inputs['Instances'])
        other = self.tree.nodes.new('ComputeNodeOutput')
        self.tree.links.new(duplicate.outputs['Copies'], other.inputs['Instances'])
        self.assertEqual(len(self.tree.links), 3)
        self.assertEqual(duplicate.inputs['Count'].default_value, 1)

    def test_buffer_and_geometry_are_distinct_resource_types(self):
        allocate = self.tree.nodes.new('ComputeNodeBufferAllocate')
        fill = self.tree.nodes.new('ComputeNodeBufferFill')
        source = self.tree.nodes.new('ComputeNodeLODSource')
        self.assertEqual(allocate.outputs['Buffer'].bl_idname, 'NodeSocketComputeBuffer')
        self.assertEqual(fill.inputs['Buffer'].bl_idname, 'NodeSocketComputeBuffer')
        self.assertEqual(source.outputs['Geometry'].bl_idname, 'NodeSocketComputeGeometry')
        self.assertNotEqual(source.outputs['Geometry'].bl_idname, allocate.outputs['Buffer'].bl_idname)

    def test_transform_defaults_preserve_instances(self):
        node = self.tree.nodes.new('ComputeNodeTransformInstances')
        self.assertEqual(tuple(node.inputs['Translation'].default_value), (0.0, 0.0, 0.0))
        self.assertEqual(tuple(node.inputs['Rotation'].default_value), (0.0, 0.0, 0.0))
        self.assertEqual(tuple(node.inputs['Scale'].default_value), (1.0, 1.0, 1.0))

    def test_grid_reflection_mask_survives_reload(self):
        node = self.tree.nodes.new('ComputeNodeGridRead')
        self.assertEqual(node.reflection_mask, 0)
        node.reflection_mask = 3
        node.inputs['Offset X'].default_value = -1
        name = self.tree.name
        node_name = node.name
        self.tree.use_fake_user = True
        with tempfile.TemporaryDirectory() as directory:
            path = str(Path(directory) / 'grid_reflection.blend')
            bpy.ops.wm.save_as_mainfile(filepath=path)
            bpy.ops.wm.open_mainfile(filepath=path)
            self.tree = bpy.data.node_groups[name]
            node = self.tree.nodes[node_name]
            self.assertEqual(node.reflection_mask, 3)
            self.assertEqual(node.inputs['Offset X'].default_value, -1)

    def test_vertex_tree_rejects_compute_nodes(self):
        vertex = bpy.data.node_groups.new('VertexDomainRegression', 'VertexNodeTree')
        try:
            with self.assertRaises(RuntimeError):
                vertex.nodes.new('ComputeNodeDuplicateInstances')
        finally:
            bpy.data.node_groups.remove(vertex)


if __name__ == '__main__':
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(ComputeGraphTest))
    if not result.wasSuccessful():
        raise SystemExit(1)
