# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: Apache-2.0

# blender --background --factory-startup --python tests/python/compute_nodes.py

import os
import sys
import tempfile
import unittest

import bpy


class ComputeNodeTreeTest(unittest.TestCase):
    def setUp(self):
        bpy.ops.wm.read_factory_settings(use_empty=True)

    def new_tree(self, name="Compute Test"):
        return bpy.data.node_groups.new(name, "ComputeNodeTree")

    def new_object(self, name="Object"):
        obj = bpy.data.objects.new(name, bpy.data.meshes.new(name + " Mesh"))
        bpy.context.scene.collection.objects.link(obj)
        return obj

    def test_tree_is_an_independent_main_id(self):
        tree = self.new_tree()
        self.assertIsInstance(tree, bpy.types.ComputeNodeTree)
        self.assertEqual(tree.type, 'COMPUTE')
        self.assertFalse(tree.is_embedded_data)
        self.assertEqual(len(tree.nodes), 0)

    def test_editor_new_tree_has_current_instance_output(self):
        self.assertEqual(bpy.ops.node.new_node_tree(type='ComputeNodeTree', name="Editor Compute"),
                         {'FINISHED'})
        tree = bpy.data.node_groups["Editor Compute"]
        self.assertCountEqual([n.bl_idname for n in tree.nodes],
                              ["ComputeNodeCurrentInstance", "ComputeNodeOutput"])
        self.assertEqual(len(tree.links), 1)
        self.assertEqual(tree.links[0].from_socket.bl_idname, "NodeSocketComputeInstances")
        self.assertEqual(tree.links[0].to_socket.bl_idname, "NodeSocketComputeInstances")

    def test_objects_share_release_and_copy_tree(self):
        tree = self.new_tree()
        first, second = self.new_object("First"), self.new_object("Second")
        self.assertIsNone(first.compute_node_tree)
        users = tree.users
        first.compute_node_tree = tree
        second.compute_node_tree = tree
        self.assertEqual(tree.users, users + 2)
        copied = first.copy()
        self.assertEqual(copied.compute_node_tree, tree)
        self.assertEqual(tree.users, users + 3)
        bpy.data.objects.remove(copied)
        first.compute_node_tree = None
        bpy.data.objects.remove(second, do_unlink=True)
        self.assertEqual(tree.users, users)

    def test_object_rejects_other_tree_domains(self):
        obj = self.new_object()
        for tree_type in ("ShaderNodeTree", "GeometryNodeTree", "VertexNodeTree"):
            with self.subTest(tree_type=tree_type):
                with self.assertRaises(TypeError):
                    obj.compute_node_tree = bpy.data.node_groups.new("Other", tree_type)
                self.assertIsNone(obj.compute_node_tree)

    def test_resource_sockets_and_node_groups(self):
        tree = self.new_tree()
        expected = {
            "ComputeNodeCurrentInstance": "NodeSocketComputeInstances",
            "ComputeNodeBufferAllocate": "NodeSocketComputeBuffer",
            "ComputeNodeLODSource": "NodeSocketComputeGeometry",
        }
        for node_type, socket_type in expected.items():
            node = tree.nodes.new(node_type)
            self.assertIn(socket_type, [s.bl_idname for s in node.outputs])
        for node_type, socket_type in (("ComputeNodeStreamInfo", "NodeSocketComputeInstances"),
                                       ("ComputeNodeBufferInfo", "NodeSocketComputeBuffer")):
            node = tree.nodes.new(node_type)
            self.assertEqual(node.inputs[0].bl_idname, socket_type)
            self.assertCountEqual([s.name for s in node.outputs], ["Count", "Capacity", "Overflow"])
        child = self.new_tree("Child")
        group = tree.nodes.new("ComputeNodeGroup")
        group.node_tree = child
        self.assertEqual(group.node_tree, child)
        self.assertEqual(child.users, 1)
        group.node_tree = None
        self.assertEqual(child.users, 0)

    def test_resource_interfaces_keep_exact_types(self):
        tree, child = self.new_tree(), self.new_tree("Resource Group")
        resource_types = ("NodeSocketComputeInstances", "NodeSocketComputeBuffer",
                          "NodeSocketComputeGeometry")
        for socket_type in resource_types:
            child.interface.new_socket(name=socket_type, in_out='INPUT', socket_type=socket_type)
            child.interface.new_socket(name=socket_type, in_out='OUTPUT', socket_type=socket_type)
        group = tree.nodes.new("ComputeNodeGroup")
        group.node_tree = child
        self.assertCountEqual([s.bl_idname for s in group.inputs], resource_types)
        self.assertCountEqual([s.bl_idname for s in group.outputs], resource_types)
        self.assertTrue(bpy.types.ComputeNodeGroup.poll(tree))
        self.assertFalse(bpy.types.ComputeNodeGroup.poll(
            bpy.data.node_groups.new("Wrong Domain", "GeometryNodeTree")))
        self.new_object("Resource Owner").compute_node_tree = tree
        with tempfile.TemporaryDirectory() as directory:
            filepath = os.path.join(directory, "compute_resource_interfaces.blend")
            bpy.ops.wm.save_as_mainfile(filepath=filepath)
            bpy.ops.wm.open_mainfile(filepath=filepath)
            restored = bpy.data.objects["Resource Owner"].compute_node_tree.nodes[0]
            self.assertCountEqual([s.bl_idname for s in restored.inputs], resource_types)
            self.assertCountEqual([s.bl_idname for s in restored.outputs], resource_types)

    def test_shared_math_nodes_are_allowed_but_fragment_nodes_are_rejected(self):
        tree = self.new_tree()
        for node_type in ("ShaderNodeMath", "ShaderNodeVectorMath", "ShaderNodeValue",
                          "ShaderNodeRGB", "ShaderNodeCombineXYZ", "ShaderNodeSeparateXYZ",
                          "FunctionNodeInputVector", "ShaderNodeClamp", "ShaderNodeMapRange", "ShaderNodeMix",
                          "ComputeNodeCompare", "ComputeNodeSwitch", "ComputeNodeRandom",
                          "ComputeNodeTime", "ComputeNodeCamera", "NodeReroute", "NodeFrame"):
            with self.subTest(node_type=node_type):
                self.assertEqual(tree.nodes.new(node_type).bl_idname, node_type)
        for node_type in ("ShaderNodeBsdfPrincipled", "ShaderNodeOutputMaterial"):
            with self.subTest(node_type=node_type), self.assertRaises(RuntimeError):
                tree.nodes.new(node_type)

    def test_lod_object_reference_is_counted_remapped_and_saved(self):
        tree = self.new_tree()
        owner = self.new_object("Owner")
        source = self.new_object("LOD Source")
        owner.compute_node_tree = tree
        node = tree.nodes.new("ComputeNodeLODSource")
        object_input = next(s for s in node.inputs if s.bl_idname == "NodeSocketObject")
        users = source.users
        object_input.default_value = source
        self.assertEqual(source.users, users + 1)
        replacement = self.new_object("Remapped Source")
        source.user_remap(replacement)
        self.assertEqual(object_input.default_value, replacement)
        with tempfile.TemporaryDirectory() as directory:
            filepath = os.path.join(directory, "compute_lod_reference.blend")
            bpy.ops.wm.save_as_mainfile(filepath=filepath)
            bpy.ops.wm.open_mainfile(filepath=filepath)
            node = bpy.data.objects["Owner"].compute_node_tree.nodes[0]
            object_input = next(s for s in node.inputs if s.bl_idname == "NodeSocketObject")
            self.assertEqual(object_input.default_value, bpy.data.objects["Remapped Source"])

    def test_undo_redo_restores_reference(self):
        bpy.context.preferences.edit.use_global_undo = True
        bpy.ops.ed.undo_push(message="Initial compute state")
        obj = self.new_object("Undo Object")
        first, second = self.new_tree(), self.new_tree("Second Compute")
        first.use_fake_user = second.use_fake_user = True
        obj.compute_node_tree = first
        bpy.ops.ed.undo_push(message="First compute tree")
        obj.compute_node_tree = second
        bpy.ops.ed.undo_push(message="Second compute tree")
        bpy.ops.ed.undo()
        self.assertEqual(bpy.data.objects["Undo Object"].compute_node_tree,
                         bpy.data.node_groups["Compute Test"])
        bpy.ops.ed.redo()
        self.assertEqual(bpy.data.objects["Undo Object"].compute_node_tree,
                         bpy.data.node_groups["Second Compute"])

    def test_save_reload_preserves_shared_tree_and_group(self):
        tree, child = self.new_tree(), self.new_tree("Child")
        group = tree.nodes.new("ComputeNodeGroup")
        group.node_tree = child
        for name in ("First", "Second"):
            self.new_object(name).compute_node_tree = tree
        with tempfile.TemporaryDirectory() as directory:
            filepath = os.path.join(directory, "compute_nodes.blend")
            bpy.ops.wm.save_as_mainfile(filepath=filepath)
            bpy.ops.wm.open_mainfile(filepath=filepath)
            tree = bpy.data.objects["First"].compute_node_tree
            self.assertEqual(tree, bpy.data.objects["Second"].compute_node_tree)
            self.assertEqual(tree, bpy.data.node_groups["Compute Test"])
            self.assertEqual(tree.users, 2)
            self.assertFalse(tree.is_embedded_data)
            self.assertEqual(tree.nodes[0].node_tree, bpy.data.node_groups["Child"])


if __name__ == "__main__":
    result = unittest.TextTestRunner(verbosity=2).run(
        unittest.defaultTestLoader.loadTestsFromTestCase(ComputeNodeTreeTest))
    sys.exit(not result.wasSuccessful())
