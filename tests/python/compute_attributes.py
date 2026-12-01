# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later
"""Named instance attribute API/persistence regression for custom Blender."""
import bpy
import os
import tempfile
import unittest

class ComputeAttributesTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)
        self.tree = bpy.data.node_groups.new('Named fields', 'ComputeNodeTree')
        self.tree.use_fake_user = True

    def test_real_names_and_typed_value_sockets(self):
        writer = self.tree.nodes.new('ComputeNodeSetAttribute')
        reader = self.tree.nodes.new('ComputeNodeNamedAttribute')
        for data_type, socket_type in [('FLOAT', 'VALUE'), ('INT', 'INT'),
                                       ('BOOLEAN', 'BOOLEAN'), ('VECTOR', 'VECTOR'), ('COLOR', 'RGBA')]:
            with self.subTest(data_type=data_type):
                writer.data_type = reader.data_type = data_type
                writer.inputs['Name'].default_value = 'density'
                reader.inputs['Name'].default_value = 'density'
                self.assertEqual(writer.inputs['Name'].type, 'STRING')
                self.assertEqual(reader.inputs['Name'].type, 'STRING')
                self.assertEqual(writer.inputs['Value'].type, socket_type)
                self.assertEqual(reader.outputs['Value'].type, socket_type)
                self.assertEqual(reader.outputs['Exists'].type, 'BOOLEAN')

    def test_names_types_and_values_survive_reload(self):
        writer = self.tree.nodes.new('ComputeNodeSetAttribute')
        writer.data_type = 'VECTOR'
        writer.inputs['Name'].default_value = 'wind_velocity'
        writer.inputs['Value'].default_value = (1.0, 2.0, 3.0)
        reader = self.tree.nodes.new('ComputeNodeNamedAttribute')
        reader.data_type = 'INT'
        reader.inputs['Name'].default_value = 'species_id'
        with tempfile.TemporaryDirectory() as directory:
            filepath = os.path.join(directory, 'named_fields.blend')
            bpy.ops.wm.save_as_mainfile(filepath=filepath)
            bpy.ops.wm.open_mainfile(filepath=filepath)
            tree = bpy.data.node_groups['Named fields']
            writer = next(n for n in tree.nodes if n.bl_idname == 'ComputeNodeSetAttribute')
            reader = next(n for n in tree.nodes if n.bl_idname == 'ComputeNodeNamedAttribute')
            self.assertEqual(writer.data_type, 'VECTOR')
            self.assertEqual(writer.inputs['Name'].default_value, 'wind_velocity')
            self.assertEqual(tuple(writer.inputs['Value'].default_value), (1.0, 2.0, 3.0))
            self.assertEqual(reader.data_type, 'INT')
            self.assertEqual(reader.inputs['Name'].default_value, 'species_id')

if __name__ == '__main__':
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(ComputeAttributesTest))
    raise SystemExit(not result.wasSuccessful())
