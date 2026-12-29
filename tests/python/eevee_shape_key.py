# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE relative shape key attributes and GPU armature deformation."""

import os
import tempfile

import bpy
import numpy as np


def render(scene):
    with tempfile.TemporaryDirectory() as directory:
        scene.render.filepath = os.path.join(directory, "shape.exr")
        assert bpy.ops.render.render(write_still=True) == {"FINISHED"}
        image = bpy.data.images.load(scene.render.filepath)
        try:
            return np.array(image.pixels[:]).reshape(128, 128, 4)
        finally:
            bpy.data.images.remove(image)


def make_material():
    material = bpy.data.materials.new("Shared")
    material.use_nodes = True
    tree = material.node_tree
    tree.nodes.clear()
    attr = tree.nodes.new("ShaderNodeAttribute")
    attr.attribute_type = "SHAPE_KEY"
    attr.attribute_name = "Smile"
    separate = tree.nodes.new("ShaderNodeSeparateXYZ")
    combine = tree.nodes.new("ShaderNodeCombineXYZ")
    emission = tree.nodes.new("ShaderNodeEmission")
    output = tree.nodes.new("ShaderNodeOutputMaterial")
    tree.links.new(attr.outputs["Vector"], separate.inputs[0])
    tree.links.new(separate.outputs["X"], combine.inputs["X"])
    tree.links.new(separate.outputs["Y"], combine.inputs["Y"])
    tree.links.new(attr.outputs["Fac"], combine.inputs["Z"])
    tree.links.new(combine.outputs[0], emission.inputs["Color"])
    tree.links.new(emission.outputs[0], output.inputs["Surface"])
    return material


def panel(x, material, delta=None):
    mesh = bpy.data.meshes.new("Panel")
    mesh.from_pydata([(-0.5, -0.5, 0), (0.5, -0.5, 0), (0.5, 0.5, 0), (-0.5, 0.5, 0)],
                     [], [(0, 1, 2), (0, 2, 3)])
    mesh.materials.append(material)
    obj = bpy.data.objects.new("Panel", mesh)
    bpy.context.scene.collection.objects.link(obj)
    obj.location.x = x
    if delta is not None:
        obj.shape_key_add(name="Basis")
        ref = obj.shape_key_add(name="Reference", from_mix=False)
        ref.value = 0.0
        key = obj.shape_key_add(name="Smile", from_mix=False)
        key.relative_key = ref
        for i, point in enumerate(key.data):
            ref.data[i].co.x += 0.125
            point.co = ref.data[i].co
            point.co.x += delta[0]
            point.co.y += delta[1]
    return obj


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.eevee.taa_render_samples = 1
    scene.render.film_transparent = True
    scene.render.resolution_x = scene.render.resolution_y = 128
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "OPEN_EXR"
    scene.render.image_settings.color_mode = "RGBA"
    bpy.ops.object.camera_add(location=(0, 0, 5))
    scene.camera = bpy.context.object
    scene.camera.data.type = "ORTHO"
    scene.camera.data.ortho_scale = 4.0

    material = make_material()
    obj = panel(-1.25, material, (0.25, 0.125))
    other = panel(0, material, (0.125, 0.375))
    missing = panel(1.25, material)
    other.data.shape_keys.key_blocks["Smile"].value = 0.5
    key = obj.data.shape_keys.key_blocks["Smile"]
    for frame, value in enumerate((0.0, 0.75), 1):
        key.value = value
        key.keyframe_insert("value", frame=frame)
    for frame, value in enumerate((0.0, 0.75), 1):
        scene.frame_set(frame)
        pixels = render(scene)
        expected = [(0.25, 0.125, value, 1), (0.125, 0.375, 0.5, 1), (0, 0, 0, 1)]
        np.testing.assert_allclose(pixels[64, [24, 64, 104]], expected, atol=0.005)

    # Move one corner independently so a uniform translation cannot match the outline.
    other.hide_render = missing.hide_render = True
    obj.location.x = 0
    scene.camera.data.ortho_scale = 2.5
    key.data[2].co.x += 0.5
    key.data[2].co.y += 0.375
    uv = obj.data.uv_layers.new(name="Surface")
    for loop in obj.data.loops:
        co = obj.data.vertices[loop.vertex_index].co
        uv.uv[loop.index].vector = (co.x + 0.5, co.y + 0.5)
    bpy.ops.object.armature_add()
    rig = bpy.context.object
    bone = rig.pose.bones[0]
    bone.location.x = -0.125
    obj.vertex_groups.new(name=bone.name).add([0, 1, 2, 3], 1.0, "REPLACE")
    modifier = obj.modifiers.new("Armature", "ARMATURE")
    modifier.object = rig
    previous = None
    for frame in (1, 2):
        scene.frame_set(frame)
        modifier.use_gpu_skinning = False
        cpu = render(scene)[:, :, 3] > 0.5
        modifier.use_gpu_skinning = True
        # An image match alone would also pass if both paths deformed on the CPU.
        evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
        np.testing.assert_allclose(evaluated.data.vertices[2].co, (0.5, 0.5, 0.0), atol=1e-6)
        gpu = render(scene)[:, :, 3] > 0.5
        assert cpu.sum() > 2000
        assert (cpu & gpu).sum() / (cpu | gpu).sum() > 0.99, frame
        if previous is not None:
            assert (previous ^ cpu).sum() > 500
        previous = cpu

    # Move the entire shape outside both the rest and the bone-only bounds.
    for point in key.data:
        point.co.x += 8.0
    scene.camera.location.x = 6.0
    modifier.use_gpu_skinning = False
    cpu = render(scene)[:, :, 3] > 0.5
    modifier.use_gpu_skinning = True
    gpu = render(scene)[:, :, 3] > 0.5
    assert cpu.sum() > 2000
    assert (cpu & gpu).sum() / (cpu | gpu).sum() > 0.99, "shape outside armature bounds"
    scene.camera.location.x = 0.0
    for point in key.data:
        point.co.x -= 8.0

    # A pre-armature modifier must receive the mixed coordinates, even if it is a no-op.
    obj.modifiers.new("Before rig", "SMOOTH").factor = 0.0
    obj.modifiers.move(1, 0)
    evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
    np.testing.assert_allclose(evaluated.data.vertices[2].co, (1.0625, 0.875, 0.0), atol=1e-6)

    # Bent surface with a masked, unskinned corner. Compare interpolated normals too.
    obj.modifiers.remove(obj.modifiers[0])
    # Isolate morph normals: partial bone translation changes CPU post-armature normals.
    bone.location.x = 0.0
    obj.vertex_groups[bone.name].remove([2])
    mask = obj.vertex_groups.new(name="Mask")
    mask.add([2], 0.5, "REPLACE")
    key.vertex_group = mask.name
    key.data[2].co.z = 1.0
    for polygon in obj.data.polygons:
        polygon.use_smooth = True
    tree = material.node_tree
    geometry = tree.nodes.new("ShaderNodeNewGeometry")
    tree.links.new(geometry.outputs["Normal"], tree.nodes.get("Emission").inputs["Color"])
    modifier.use_gpu_skinning = False
    cpu = render(scene)
    modifier.use_gpu_skinning = True
    gpu = render(scene)
    interior = (cpu[:, :, 3] > 0.99) & (gpu[:, :, 3] > 0.99)
    assert interior.sum() > 2000
    assert np.ptp(cpu[:, :, 2][interior]) > 0.01
    np.testing.assert_allclose(cpu[interior], gpu[interior], atol=0.005)
    np.testing.assert_allclose(cpu[:, :, 3], gpu[:, :, 3], atol=0.005)

    tangent = tree.nodes.new("ShaderNodeTangent")
    tangent.direction_type = "UV_MAP"
    tangent.uv_map = "Surface"
    tree.links.new(tangent.outputs[0], tree.nodes.get("Emission").inputs["Color"])
    for hq in (False, True):
        scene.render.use_high_quality_normals = hq
        modifier.use_gpu_skinning = False
        cpu = render(scene)
        modifier.use_gpu_skinning = True
        gpu = render(scene)
        assert np.ptp(cpu[:, :, 2][interior]) > 0.01
        np.testing.assert_allclose(cpu[interior], gpu[interior], atol=0.005)

    # Split the second triangle at the diagonal, then mirror its UV orientation.
    # A collapsed UV face must still use the compatible MikkTSpace path.
    for coords in (((0.2, 0.1), (0.8, 0.6), (0.1, 1.0)),
                   ((0, 0), (1, 1), (1, 0)),
                   ((0, 0), (0, 0), (0, 0))):
        for i, pair in enumerate(coords, 3):
            obj.data.uv_layers["Surface"].uv[i].vector = pair
        obj.data.update()
        modifier.use_gpu_skinning = False
        cpu = render(scene)
        modifier.use_gpu_skinning = True
        gpu = render(scene)
        np.testing.assert_allclose(cpu[interior], gpu[interior], atol=0.005)


if __name__ == "__main__":
    main()
