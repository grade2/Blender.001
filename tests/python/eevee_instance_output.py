# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check the EEVEE Instance Output shader zone in a headless render.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import tempfile

import bpy
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Vector


SIZE = 96
SOURCE = (1.6, -1.35, -4.0)
FIRST_INSTANCE = (-2.2, 1.1, -3.5)
STEP = 1.45
NATIVE_RGB = (0.8, 0.05, 0.25)
PROBES = (SOURCE,) + tuple(
    (FIRST_INSTANCE[0] + STEP * index, *FIRST_INSTANCE[1:]) for index in range(4)
)


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 16
    scene.eevee.use_raytracing = False
    scene.render.resolution_x = scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'

    camera = bpy.data.cameras.new('Camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = 6.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)

    mesh = bpy.data.meshes.new('Front-facing quad')
    mesh.from_pydata([(-0.5, -0.5, 0), (0.5, -0.5, 0), (0.5, 0.5, 0), (-0.5, 0.5, 0)], [], [(0, 1, 2, 3)])
    mesh.update()
    obj = bpy.data.objects.new(mesh.name, mesh)
    obj.location = SOURCE
    scene.collection.objects.link(obj)

    material = bpy.data.materials.new('Native and instance surfaces')
    material.use_backface_culling = False
    mesh.materials.append(material)
    tree = material.node_tree
    tree.nodes.clear()
    emission = tree.nodes.new('ShaderNodeEmission')
    emission.inputs['Color'].default_value = (*NATIVE_RGB, 1)
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    return scene, material


def scale_add(tree, value, scale, add):
    node = tree.nodes.new('ShaderNodeMath')
    node.operation = 'MULTIPLY_ADD'
    tree.links.new(value, node.inputs[0])
    node.inputs[1].default_value = scale
    node.inputs[2].default_value = add
    return node.outputs[0]


def make_zone(tree):
    for name in ('ShaderNodeInstanceOutputInput', 'ShaderNodeInstanceOutputOutput'):
        assert hasattr(bpy.types, name), f'{name} is not registered'
    zone_input = tree.nodes.new('ShaderNodeInstanceOutputInput')
    zone_output = tree.nodes.new('ShaderNodeInstanceOutputOutput')
    assert zone_input.pair_with_output(zone_output), 'Instance Output pairing failed'
    count = zone_input.inputs['Count']
    assert count.type == 'INT' and count.default_value == 1, (count.type, count.default_value)
    index = zone_input.outputs['Index']
    instance_count = zone_input.outputs['Count']
    assert zone_output.inputs['Surface'].type == 'SHADER'
    assert zone_output.inputs['Position'].type == 'VECTOR'

    # Position is an absolute world-space vertex position, offset from the source geometry.
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    offset = tree.nodes.new('ShaderNodeCombineXYZ')
    delta = Vector(FIRST_INSTANCE) - Vector(SOURCE)
    offset_x = scale_add(tree, index, STEP, delta.x)
    tree.links.new(offset_x, offset.inputs['X'])
    offset.inputs['Y'].default_value = delta.y
    offset.inputs['Z'].default_value = delta.z
    position = tree.nodes.new('ShaderNodeVectorMath')
    position.operation = 'ADD'
    tree.links.new(geometry.outputs['Position'], position.inputs[0])
    tree.links.new(offset.outputs[0], position.inputs[1])
    tree.links.new(position.outputs['Vector'], zone_output.inputs['Position'])

    # Read Index and Count independently in the instance surface.
    color = tree.nodes.new('ShaderNodeCombineColor')
    tree.links.new(scale_add(tree, index, 0.25, 0.15), color.inputs['Red'])
    tree.links.new(scale_add(tree, instance_count, 0.2, 0.1), color.inputs['Green'])
    color.inputs['Blue'].default_value = 0.55
    emission = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(color.outputs[0], emission.inputs['Color'])
    tree.links.new(emission.outputs[0], zone_output.inputs['Surface'])
    return count, zone_output, emission.outputs[0], geometry.outputs['Backfacing'], offset_x.node.inputs[2]


def render_samples(scene, filepath):
    bpy.context.view_layer.update()
    coordinates = [world_to_camera_view(scene, scene.camera, Vector(point)) for point in PROBES]
    scene.render.filepath = str(filepath)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(filepath))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        samples = []
        for uv in coordinates:
            x, y = int(uv.x * SIZE), int(uv.y * SIZE)
            assert 0 <= x < SIZE and 0 <= y < SIZE, (x, y)
            offset = 4 * (y * SIZE + x)
            samples.append(tuple(image.pixels[offset:offset + 4]))
        return samples
    finally:
        bpy.data.images.remove(image)


def assert_samples(scene, filepath, label, native, count):
    actual = render_samples(scene, filepath)
    expected = [NATIVE_RGB if native else None]
    expected.extend((0.15 + 0.25 * index, 0.1 + 0.2 * count, 0.55) if index < count else None
                    for index in range(len(PROBES) - 1))
    print(f'{label}: {actual}', flush=True)
    for point, rgba, rgb in zip(PROBES, actual, expected):
        assert all(map(math.isfinite, rgba)), (label, point, rgba)
        if rgb is None:
            assert rgba[3] < 0.01, (label, point, rgba, 'expected transparent')
        else:
            assert rgba[3] > 0.99 and all(abs(a - b) < 0.02 for a, b in zip(rgba, rgb)), (
                label, point, rgba, rgb,
            )


def check_backfaces(scene, material, filepath, zone_output, emission, backfacing):
    tree = material.node_tree
    transparent = tree.nodes.new('ShaderNodeBsdfTransparent')
    mix = tree.nodes.new('ShaderNodeMixShader')
    tree.links.new(backfacing, mix.inputs[0])
    tree.links.new(transparent.outputs[0], mix.inputs[1])
    tree.links.new(emission, mix.inputs[2])
    tree.links.new(mix.outputs[0], zone_output.inputs['Surface'])
    assert_samples(scene, filepath, 'Transparent instance fronts', native=True, count=0)

    scene.camera.location.z = -8.0
    scene.camera.rotation_euler.x = math.pi
    assert_samples(scene, filepath, 'Visible instance and native backs', native=True, count=3)
    material.use_backface_culling = True
    assert_samples(scene, filepath, 'Native backs culled, instance backs visible', native=False, count=3)


def make_overlapping_layers(material, zone_output, emission, offset_x):
    tree = material.node_tree
    # All three instances project onto the same pixels. Each contributes a distinct
    # red value at half opacity, so the result depends on instance submission order.
    offset_x.node.inputs[1].default_value = 0.0
    transparent = tree.nodes.new('ShaderNodeBsdfTransparent')
    mix = tree.nodes.new('ShaderNodeMixShader')
    mix.inputs[0].default_value = 0.5
    tree.links.new(transparent.outputs[0], mix.inputs[1])
    tree.links.new(emission, mix.inputs[2])
    tree.links.new(mix.outputs[0], zone_output.inputs['Surface'])


def assert_layer_samples(scene, filepath, label, visible):
    # Premultiplied source-over in ascending Index order: 0, 1, then 2.
    expected = (0.4436, 0.6123, 0.4810, 0.875)
    native, layers, *_ = render_samples(scene, filepath)
    print(f'{label}: native={native}, layers={layers}', flush=True)
    assert all(abs(a - b) < 0.02 for a, b in zip(native, (*NATIVE_RGB, 1.0))), (label, native)
    if visible:
        assert all(abs(a - b) < 0.02 for a, b in zip(layers, expected)), (label, layers, expected)
    else:
        assert layers[3] < 0.01, (label, layers, 'expected transparent')


def check_back_faces_only(scene, material, filepath, zone_output, emission, offset_x):
    make_overlapping_layers(material, zone_output, emission, offset_x)
    assert_layer_samples(scene, filepath, 'Default draws overlapping fronts in ascending order', visible=True)
    zone_output.use_back_faces_only = True
    assert_layer_samples(scene, filepath, 'Back Faces Only culls overlapping fronts', visible=False)

    scene.camera.location.z = -8.0
    scene.camera.rotation_euler.x = math.pi
    assert_layer_samples(scene, filepath, 'Back Faces Only draws overlapping backs in ascending order', visible=True)
    zone_output.use_back_faces_only = False
    assert_layer_samples(scene, filepath, 'Disabled option draws overlapping backs in ascending order', visible=True)

    scene.camera.location.z = 0.0
    scene.camera.rotation_euler.x = 0.0
    assert_layer_samples(scene, filepath, 'Disabled option restores overlapping fronts', visible=True)
    offset_x.node.inputs[1].default_value = STEP


def check_transparency_order(filepath):
    scene, material = make_scene()
    material.surface_render_method = 'BLENDED'
    material.use_transparency_overlap = True
    tree = material.node_tree
    _, zone, _, _, offset_x = make_zone(tree)
    native = next(node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL')
    # Project both surfaces onto the same pixels, with the instance behind the source.
    offset_x.default_value = 0.0
    offset = next(node for node in tree.nodes if node.type == 'COMBXYZ')
    offset.inputs['Y'].default_value = 0.0
    offset.inputs['Z'].default_value = -0.5
    for output in (native, zone):
        surface = output.inputs['Surface']
        mix = tree.nodes.new('ShaderNodeMixShader')
        mix.inputs[0].default_value = 0.5
        tree.links.new(tree.nodes.new('ShaderNodeBsdfTransparent').outputs[0], mix.inputs[1])
        tree.links.new(surface.links[0].from_socket, mix.inputs[2])
        tree.links.new(mix.outputs[0], surface)

    # Premultiplied source-over: 0.5 * last + 0.25 * first, alpha = 0.75.
    original_last = (0.4375, 0.1, 0.2625, 0.75)
    instance_last = (0.275, 0.1625, 0.3375, 0.75)
    for order, expected in (('AUTO', instance_last), ('BEFORE_ORIGINAL', original_last),
                            ('AFTER_ORIGINAL', instance_last), ('AUTO', instance_last)):
        zone.transparency_order = order
        actual = render_samples(scene, filepath)[0]
        print(f'Blended {order}: {actual}', flush=True)
        assert all(abs(a - b) < 0.02 for a, b in zip(actual, expected)), (order, actual, expected)


def check_constant_position_default(scene, material, filepath, zone_output):
    tree = material.node_tree
    position = zone_output.inputs["Position"]
    for link in list(position.links):
        tree.links.remove(link)
    # Constant absolute positions collapse the instances to a point. They must not silently
    # fall back to the source mesh position when the material output uses an AUTO socket.
    position.default_value = (0.0, 0.0, -3.5)

    native = next(node for node in tree.nodes if node.type == "OUTPUT_MATERIAL")
    surface = native.inputs["Surface"]
    for link in list(surface.links):
        tree.links.remove(link)
    transparent = tree.nodes.new("ShaderNodeBsdfTransparent")
    tree.links.new(transparent.outputs[0], surface)

    actual = render_samples(scene, filepath)
    print(f"Constant Position default: {actual}", flush=True)
    assert all(rgba[3] < 0.01 for rgba in actual), actual


def check_live_edits():
    scene, material = make_scene()
    tree = material.node_tree
    count, zone_output, emission, _, offset = make_zone(tree)
    assert hasattr(zone_output, 'use_back_faces_only'), 'Instance Output is missing the back-faces-only option'
    assert zone_output.use_back_faces_only is False
    assert zone_output.use_smooth_normals is True
    assert zone_output.transparency_order == 'AUTO'
    bpy.context.view_layer.update()
    updates = set()

    def record_updates(_scene, depsgraph):
        updates.update(update.id.original for update in depsgraph.updates)

    bpy.app.handlers.depsgraph_update_post.append(record_updates)
    try:
        count.default_value = 2
        bpy.context.view_layer.update()
        assert material in updates, 'Instance count edit did not update the material'

        zone_output.use_back_faces_only = True
        zone_output.use_smooth_normals = False
        for order in ('BEFORE_ORIGINAL', 'AFTER_ORIGINAL', 'AUTO'):
            updates.clear()
            zone_output.transparency_order = order
            bpy.context.view_layer.update()
            assert zone_output.transparency_order == order
            assert zone_output.use_back_faces_only and not zone_output.use_smooth_normals
            assert material in updates, ('Transparency Order edit did not update the material', order)
        zone_output.use_back_faces_only = False
        zone_output.use_smooth_normals = True

        for enabled in (True, False):
            updates.clear()
            zone_output.use_back_faces_only = enabled
            bpy.context.view_layer.update()
            assert zone_output.use_back_faces_only is enabled
            assert material in updates, ('Back Faces Only edit did not update the material', enabled)

        for enabled in (False, True):
            updates.clear()
            zone_output.use_smooth_normals = enabled
            bpy.context.view_layer.update()
            assert zone_output.use_smooth_normals is enabled
            assert zone_output.use_back_faces_only is False
            assert material in updates, ('Smooth Normals edit did not update the material', enabled)

        updates.clear()
        offset.default_value += 0.5
        bpy.context.view_layer.update()
        assert material in updates, 'Instance position math edit did not update the material'

        updates.clear()
        emission.node.inputs['Strength'].default_value = 2.0
        bpy.context.view_layer.update()
        assert material in updates, 'Instance surface value edit did not update the material'

        updates.clear()
        tree.links.remove(zone_output.inputs['Surface'].links[0])
        bpy.context.view_layer.update()
        assert material in updates, 'Instance surface unlink did not update the material'
    finally:
        bpy.app.handlers.depsgraph_update_post.remove(record_updates)


def main():
    check_live_edits()
    scene, material = make_scene()
    count, zone_output, emission, backfacing, offset_x = make_zone(material.node_tree)
    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'instance_output.exr'
        assert_samples(scene, filepath, 'Default Count = 1', native=True, count=1)
        count.default_value = 0
        assert_samples(scene, filepath, 'Count = 0', native=True, count=0)
        count.default_value = 3
        assert_samples(scene, filepath, 'Count = 3', native=True, count=3)
        source = next(obj for obj in scene.objects if obj.type == 'MESH')
        source.location.x += 50
        offset_x.default_value -= 50
        assert_samples(scene, filepath, 'Offscreen source, visible instances', native=False, count=3)
        source.location.x = SOURCE[0]
        offset_x.default_value = FIRST_INSTANCE[0] - SOURCE[0]
        check_back_faces_only(scene, material, filepath, zone_output, emission, offset_x)
        check_backfaces(scene, material, filepath, zone_output, emission, backfacing)
        check_constant_position_default(scene, material, filepath, zone_output)
        check_transparency_order(filepath)


if __name__ == '__main__':
    main()
