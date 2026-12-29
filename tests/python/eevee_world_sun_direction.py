# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Numerical regression test for the EEVEE World Sun Direction node."""

import math
import tempfile
from pathlib import Path

import bpy
from mathutils import Vector


WIDTH = HEIGHT = 8
TOLERANCE = 0.02


def render_world(scene):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'world.exr'
        scene.render.filepath = str(path)
        scene.render.image_settings.file_format = 'OPEN_EXR'
        scene.render.image_settings.color_mode = 'RGBA'
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        try:
            pixels = image.pixels[:]
            offset = ((HEIGHT // 2) * WIDTH + WIDTH // 2) * 4
            return Vector(pixels[offset:offset + 3])
        finally:
            bpy.data.images.remove(image)


def assert_pixel(actual, expected, label):
    assert all(math.isfinite(value) for value in actual), f'{label}: non-finite pixel {actual}'
    assert (actual - Vector(expected)).length < TOLERANCE, f'{label}: {tuple(actual)} != {expected}'


def make_world(scene):
    world = bpy.data.worlds.new('World Sun Direction Test World')
    scene.world = world
    nodes = world.node_tree.nodes
    links = world.node_tree.links
    nodes.clear()

    output = nodes.new('ShaderNodeOutputWorld')
    background = nodes.new('ShaderNodeBackground')
    background.inputs['Strength'].default_value = 1.0
    links.new(background.outputs['Background'], output.inputs['Surface'])

    sun_node = nodes.new('ShaderNodeWorldSunDirection')
    separate = nodes.new('ShaderNodeSeparateXYZ')
    combine = nodes.new('ShaderNodeCombineXYZ')
    links.new(sun_node.outputs['Direction'], separate.inputs['Vector'])
    for axis in 'XYZ':
        remap = nodes.new('ShaderNodeMath')
        remap.operation = 'MULTIPLY_ADD'
        remap.inputs[1].default_value = 0.5
        remap.inputs[2].default_value = 0.5
        links.new(separate.outputs[axis], remap.inputs[0])
        links.new(remap.outputs[0], combine.inputs[axis])
    links.new(combine.outputs['Vector'], background.inputs['Color'])
    return world, sun_node


def check_bindings(scene, a, sun_a):
    tree = scene.world.node_tree
    sun_b = bpy.data.objects.new("Second Sun", bpy.data.lights.new("Second Sun", "SUN"))
    scene.collection.objects.link(sun_b)
    sun_b.rotation_euler.y = math.pi / 2
    b = tree.nodes.new(a.bl_idname)
    b.object = sun_b
    separate = next(n for n in tree.nodes if n.bl_idname == "ShaderNodeSeparateXYZ")
    socket = separate.inputs[0]
    tree.links.new(b.outputs[0], socket)
    assert not a.outputs[0].is_linked
    assert_pixel(render_world(scene), (1, 0.5, 0.5), "ignore disconnected A")
    b.object = None
    assert_pixel(render_world(scene), (0.5, 0.5, 0.5), "B cleared with A disconnected")
    b.object = sun_b
    group = bpy.data.node_groups.new("Sun group", "ShaderNodeTree")
    group.interface.new_socket(name="Direction", in_out="OUTPUT", socket_type="NodeSocketVector")
    nested = group.nodes.new(a.bl_idname)
    nested.object = sun_b
    group.links.new(nested.outputs[0], group.nodes.new("NodeGroupOutput").inputs[0])
    instance = tree.nodes.new("ShaderNodeGroup")
    instance.node_tree = group
    tree.links.new(instance.outputs[0], socket)
    assert_pixel(render_world(scene), (1, 0.5, 0.5), "nested Sun")
    tree.nodes.remove(instance)
    bpy.data.node_groups.remove(group)
    add = tree.nodes.new("ShaderNodeVectorMath")
    add.operation = "ADD"
    tree.links.new(a.outputs[0], add.inputs[0])
    tree.links.new(b.outputs[0], add.inputs[1])
    tree.links.new(add.outputs[0], socket)
    assert_pixel(render_world(scene), (1, 0.5, 1), "two independent directions")
    sun_a.rotation_euler.x = math.pi / 2
    assert_pixel(render_world(scene), (1, 0, 0.5), "rotate only A")
    sun_b.scale.z = 0
    assert_pixel(render_world(scene), (0.5, 0, 0.5), "degenerate B")
    sun_b.scale.z = 3
    assert_pixel(render_world(scene), (1, 0, 0.5), "normalized B before removal")
    bpy.data.objects.remove(sun_b, do_unlink=True)
    assert b.object is None
    assert_pixel(render_world(scene), (0.5, 0, 0.5), "deleted B")
    tree.nodes.remove(add)
    tree.nodes.remove(b)
    tree.links.new(a.outputs[0], socket)
    sun_a.rotation_euler.x = 0


def check_transform_updates(scene, sun):
    layer = bpy.context.view_layer
    layer.update()
    updates = set()

    def collect(_scene, depsgraph):
        updates.update(update.id.original for update in depsgraph.updates)

    bpy.app.handlers.depsgraph_update_post.append(collect)
    try:
        for angle in (0.3, 0.6, 0):
            sun.rotation_euler.y = angle
            layer.update()
    finally:
        bpy.app.handlers.depsgraph_update_post.remove(collect)
    assert sun in updates, "Did not observe the light transform"
    assert scene.world not in updates and scene.world.node_tree not in updates, updates


def check_volume(scene, sun):
    tree = scene.world.node_tree
    output = next(n for n in tree.nodes if n.bl_idname == "ShaderNodeOutputWorld")
    background = next(n for n in tree.nodes if n.bl_idname == "ShaderNodeBackground")
    color = next(n for n in tree.nodes if n.bl_idname == "ShaderNodeCombineXYZ").outputs[0]
    background.inputs["Strength"].default_value = 0
    for light in bpy.data.lights:
        light.energy = 0
    scene.camera.data.clip_end = 20
    volume = tree.nodes.new("ShaderNodeVolumePrincipled")
    volume.inputs["Density"].default_value = 0.15
    volume.inputs["Emission Strength"].default_value = 0.1
    emission = volume.inputs["Emission Color"]
    tree.links.new(volume.outputs[0], output.inputs["Volume"])
    sun.parent = None
    for angle, expected in [(0, (0.5, 0.5, 1)), (math.pi / 2, (1, 0.5, 0.5))]:
        sun.rotation_euler.y = angle
        link = tree.links.new(color, emission)
        actual = render_world(scene)
        tree.links.remove(link)
        emission.default_value = (*expected, 1.0)
        reference = render_world(scene)
        assert max(reference) - min(reference) > 0.1
        assert_pixel(actual, reference, f"volume at {angle}")


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 2
    scene.render.resolution_x = WIDTH
    scene.render.resolution_y = HEIGHT
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.view_settings.view_transform = 'Standard'
    scene.view_settings.look = 'None'
    scene.view_settings.exposure = 0.0
    scene.view_settings.gamma = 1.0

    camera_data = bpy.data.cameras.new('World Sun Direction Camera')
    camera = bpy.data.objects.new(camera_data.name, camera_data)
    scene.collection.objects.link(camera)
    scene.camera = camera
    camera.location = (0.0, 0.0, 5.0)

    world, sun_node = make_world(scene)
    sun_data = bpy.data.lights.new('World Sun', type='SUN')
    sun_object = bpy.data.objects.new('World Sun', sun_data)
    scene.collection.objects.link(sun_object)
    sun_node.object = sun_object

    assert sun_node.object == sun_object
    assert_pixel(render_world(scene), (0.5, 0.5, 1.0), 'identity')
    check_bindings(scene, sun_node, sun_object)
    check_transform_updates(scene, sun_object)

    sun_object.rotation_euler.x = math.pi / 2
    assert_pixel(render_world(scene), (0.5, 0.0, 0.5), 'rotation')

    parent = bpy.data.objects.new('Sun Parent', None)
    scene.collection.objects.link(parent)
    parent.rotation_euler.y = math.pi / 2
    sun_object.parent = parent
    sun_object.location = (0.0, 0.0, 0.0)
    sun_object.rotation_euler = (0.0, 0.0, 0.0)
    assert_pixel(render_world(scene), (1.0, 0.5, 0.5), 'parent transform')

    area_data = bpy.data.lights.new('Area Instead Of Sun', type='AREA')
    area_object = bpy.data.objects.new('Area Instead Of Sun', area_data)
    scene.collection.objects.link(area_object)
    sun_node.object = area_object
    assert_pixel(render_world(scene), (0.5, 0.5, 0.5), 'non-Sun')

    sun_node.object = None
    assert_pixel(render_world(scene), (0.5, 0.5, 0.5), 'cleared')

    sun_node.object = sun_object
    with tempfile.TemporaryDirectory() as directory:
        path = str(Path(directory) / 'world_sun_direction.blend')
        assert bpy.ops.wm.save_as_mainfile(filepath=path, copy=True) == {'FINISHED'}
        assert bpy.ops.wm.open_mainfile(filepath=path, load_ui=False) == {'FINISHED'}
        loaded_world = bpy.context.scene.world
        loaded_node = next(node for node in loaded_world.node_tree.nodes
                           if node.bl_idname == 'ShaderNodeWorldSunDirection')
        assert loaded_node.object is not None
        assert loaded_node.object.type == 'LIGHT'
        assert loaded_node.object.data.type == 'SUN'
        assert_pixel(render_world(bpy.context.scene), (1.0, 0.5, 0.5), 'save/reload')
        check_volume(bpy.context.scene, loaded_node.object)

    print('EEVEE World Sun Direction: PASS')


if __name__ == '__main__':
    main()
