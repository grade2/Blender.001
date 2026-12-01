# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

# blender --background --factory-startup --python tests/python/vertex_nodes.py

import os
import sys
import tempfile
import unittest

import bpy


class VertexNodeTreeTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)

    def new_tree(self):
        return bpy.data.node_groups.new("Vertex Test", "VertexNodeTree")

    def test_tree_is_an_empty_main_id(self):
        tree = self.new_tree()
        self.assertIsInstance(tree, bpy.types.VertexNodeTree)
        self.assertEqual(tree.type, 'VERTEX')
        self.assertEqual(bpy.data.node_groups.get(tree.name), tree)
        self.assertFalse(tree.is_embedded_data)
        self.assertEqual(len(tree.nodes), 0)

    def test_editor_new_tree_has_passthrough_defaults(self):
        result = bpy.ops.node.new_node_tree(type='VertexNodeTree', name="Editor Vertex Tree")
        self.assertEqual(result, {'FINISHED'})
        tree = bpy.data.node_groups["Editor Vertex Tree"]
        self.assertCountEqual(
            [node.bl_idname for node in tree.nodes],
            ["VertexNodeInput", "VertexNodeOutput"],
        )
        self.assertEqual(len(tree.links), 4)
        for link in tree.links:
            self.assertEqual(link.from_node.bl_idname, "VertexNodeInput")
            self.assertEqual(link.to_node.bl_idname, "VertexNodeOutput")
            self.assertEqual(link.from_socket.name, link.to_socket.name)
        self.assertCountEqual(
            [link.to_socket.name for link in tree.links],
            ["Position", "Normal", "Tangent", "Handedness"],
        )

    def test_vertex_node_rna_properties(self):
        tree = self.new_tree()
        attribute = tree.nodes.new("VertexNodeAttribute")
        attribute.attribute_name = "deform_weight"
        self.assertEqual(attribute.attribute_name, "deform_weight")
        self.assertFalse(hasattr(attribute, "attribute_type"))
        for node_type in ("VertexNodeUVMap", "VertexNodeOutput"):
            node = tree.nodes.new(node_type)
            node.uv_map = "DeformUV"
            self.assertEqual(node.uv_map, "DeformUV")
            self.assertFalse(hasattr(node, "from_instancer"))
        texture = tree.nodes.new("VertexNodeTextureSampleLOD")
        image = bpy.data.images.new("Vertex Texture", 4, 4)
        texture.image = image
        self.assertEqual(texture.image, image)
        self.assertIsNotNone(texture.image_user)
        for name in (
            "projection", "projection_blend", "interpolation", "extension",
            "texture_mapping", "color_mapping",
        ):
            self.assertFalse(hasattr(texture, name), name)

    def test_material_has_no_vertex_tree_by_default(self):
        material = bpy.data.materials.new("Material")
        self.assertIsNone(material.vertex_node_tree)

    def test_materials_share_tree_and_release_users(self):
        tree = self.new_tree()
        first = bpy.data.materials.new("First")
        second = bpy.data.materials.new("Second")
        users = tree.users
        first.vertex_node_tree = tree
        second.vertex_node_tree = tree
        self.assertEqual(first.vertex_node_tree, second.vertex_node_tree)
        self.assertEqual(tree.users, users + 2)
        first.vertex_node_tree = None
        self.assertEqual(tree.users, users + 1)
        bpy.data.materials.remove(second)
        self.assertEqual(tree.users, users)

    def test_material_copy_shares_vertex_tree(self):
        tree = self.new_tree()
        material = bpy.data.materials.new("Original")
        material.vertex_node_tree = tree
        users = tree.users
        copied = material.copy()
        self.assertEqual(copied.vertex_node_tree, tree)
        self.assertEqual(tree.users, users + 1)
        bpy.data.materials.remove(material)
        self.assertEqual(copied.vertex_node_tree, tree)
        self.assertEqual(tree.users, users)

    def test_material_rejects_shader_tree(self):
        material = bpy.data.materials.new("Material")
        shader_tree = bpy.data.node_groups.new("Shader Test", "ShaderNodeTree")
        with self.assertRaises(TypeError):
            material.vertex_node_tree = shader_tree
        self.assertIsNone(material.vertex_node_tree)

    def test_undo_redo_restores_material_tree_reference(self):
        bpy.context.preferences.edit.use_global_undo = True
        bpy.ops.ed.undo_push(message="Initial vertex state")
        first = self.new_tree()
        first.use_fake_user = True
        second = bpy.data.node_groups.new("Second Vertex Tree", "VertexNodeTree")
        second.use_fake_user = True
        material = bpy.data.materials.new("Undo Material")
        material.use_fake_user = True
        material.vertex_node_tree = first
        bpy.ops.ed.undo_push(message="First vertex tree")
        material.vertex_node_tree = second
        bpy.ops.ed.undo_push(message="Second vertex tree")
        bpy.ops.ed.undo()
        self.assertEqual(bpy.data.materials["Undo Material"].vertex_node_tree,
                         bpy.data.node_groups["Vertex Test"])
        bpy.ops.ed.redo()
        self.assertEqual(bpy.data.materials["Undo Material"].vertex_node_tree,
                         bpy.data.node_groups["Second Vertex Tree"])

    def test_save_reload_preserves_shared_reference(self):
        tree = self.new_tree()
        for name in ("First", "Second"):
            material = bpy.data.materials.new(name)
            material.use_fake_user = True
            material.vertex_node_tree = tree
        with tempfile.TemporaryDirectory() as directory:
            filepath = os.path.join(directory, "vertex_nodes.blend")
            bpy.ops.wm.save_as_mainfile(filepath=filepath)
            bpy.ops.wm.open_mainfile(filepath=filepath)
            first = bpy.data.materials["First"]
            second = bpy.data.materials["Second"]
            self.assertEqual(first.vertex_node_tree, second.vertex_node_tree)
            self.assertEqual(first.vertex_node_tree, bpy.data.node_groups["Vertex Test"])
            self.assertFalse(first.vertex_node_tree.is_embedded_data)
            self.assertEqual(first.vertex_node_tree.users, 2)


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(VertexNodeTreeTest)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    sys.exit(not result.wasSuccessful())
