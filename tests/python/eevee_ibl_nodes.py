# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check native EEVEE IBL shader nodes with an emission readback fixture.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import tempfile

import bpy


IBL_NODES = ('ShaderNodeIBLDiffuse', 'ShaderNodeIBLReflection')
CONTROL = 'Direct light control'
WIDTH, HEIGHT = 96, 32
BLACK_TOLERANCE = 0.002


def make_panel(scene, name, x, shader_type):
    material = bpy.data.materials.new(name)
    nodes = material.node_tree.nodes
    links = material.node_tree.links
    nodes.clear()
    shader = nodes.new(shader_type)
    output = nodes.new('ShaderNodeOutputMaterial')
    if shader_type in IBL_NODES:
        assert shader.inputs['Normal'].type == 'VECTOR', f'{name}: expected a Normal vector input'
        assert shader.outputs['Color'].type == 'RGBA', f'{name}: expected a Color output'
        if shader_type == 'ShaderNodeIBLReflection':
            assert shader.inputs['Roughness'].type == 'VALUE', f'{name}: expected a Roughness float input'
        emission = nodes.new('ShaderNodeEmission')
        links.new(shader.outputs['Color'], emission.inputs['Color'])
        links.new(emission.outputs[0], output.inputs['Surface'])
    else:
        shader.inputs['Color'].default_value = (0.8, 0.8, 0.8, 1.0)
        links.new(shader.outputs[0], output.inputs['Surface'])

    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([(-0.75, -0.75, 0), (0.75, -0.75, 0), (0.75, 0.75, 0), (-0.75, 0.75, 0)],
                     [], [(0, 1, 2, 3)])
    mesh.materials.append(material)
    obj = bpy.data.objects.new(name, mesh)
    scene.collection.objects.link(obj)
    obj.location.x = x
    return shader


def render_panels(scene, path):
    scene.render.filepath = str(path)
    result = bpy.ops.render.render(write_still=True)
    assert result == {'FINISHED'}, f'EEVEE render failed: {result}'
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == (WIDTH, HEIGHT)
        assert image.channels == 4
        colors = {}
        for name, x in zip((*IBL_NODES, CONTROL), (16, 48, 80)):
            offset = (HEIGHT // 2 * WIDTH + x) * 4
            red, green, blue, alpha = image.pixels[offset:offset + 4]
            assert alpha > 0.99, f'{name}: sample did not hit an opaque panel (alpha={alpha})'
            rgb = red, green, blue
            assert all(map(math.isfinite, rgb)), f'{name} returned non-finite RGB: {rgb}'
            colors[name] = rgb
        return colors
    finally:
        bpy.data.images.remove(image)


def assert_black(description, rgb):
    assert all(abs(c) < BLACK_TOLERANCE for c in rgb), f'{description}: {rgb}'


def check_directional_world(scene, background, shaders, directory):
    tree = scene.world.node_tree
    coord = tree.nodes.new('ShaderNodeTexCoord')
    separate = tree.nodes.new('ShaderNodeSeparateXYZ')
    tree.links.new(coord.outputs['Normal'], separate.inputs[0])
    gradient = tree.nodes.new('ShaderNodeMath')
    gradient.operation = 'MULTIPLY_ADD'
    gradient.inputs[1].default_value = 0.5
    gradient.inputs[2].default_value = 0.5
    tree.links.new(separate.outputs['Z'], gradient.inputs[0])
    tree.links.new(gradient.outputs[0], background.inputs['Color'])

    # Compare the probe response to two normals on the same flat surface.
    normals = {}
    for name, shader in shaders.items():
        tree = shader.id_data
        normal = tree.nodes.new('ShaderNodeCombineXYZ')
        normal.inputs['Z'].default_value = 1.0
        tree.links.new(normal.outputs[0], shader.inputs['Normal'])
        normals[name] = normal
    roughness = shaders[IBL_NODES[1]].inputs['Roughness']
    roughness.default_value = 0.0
    aligned = render_panels(scene, directory / 'aligned.exr')
    for normal in normals.values():
        normal.inputs['X'].default_value = math.sqrt(3) / 2
        normal.inputs['Z'].default_value = 0.5
    tilted = render_panels(scene, directory / 'tilted.exr')
    for name in shaders:
        assert abs(aligned[name][0] - tilted[name][0]) > 0.03, (
            f'{name} did not respond to its linked Normal: {aligned[name]} -> {tilted[name]}'
        )

    # Use the same aligned normal for both reflection roughness values.
    name = IBL_NODES[1]
    normals[name].inputs['X'].default_value = 0.0
    normals[name].inputs['Z'].default_value = 1.0
    roughness.default_value = 1.0
    rough = render_panels(scene, directory / 'rough.exr')
    assert abs(aligned[name][0] - rough[name][0]) > 0.03, (
        f'{name} did not respond to Roughness: {aligned[name]} -> {rough[name]}'
    )
    print(f'EEVEE IBL directional world: aligned={aligned}; tilted={tilted}; rough={rough}')


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 4
    scene.eevee.use_raytracing = False
    scene.render.resolution_x, scene.render.resolution_y = WIDTH, HEIGHT
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'

    shaders = {name: make_panel(scene, name, x, name) for name, x in zip(IBL_NODES, (-2, 0))}
    make_panel(scene, CONTROL, 2, 'ShaderNodeBsdfDiffuse')

    camera = bpy.data.cameras.new('Panels camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = 6.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)
    scene.camera.location.z = 5.0

    world = bpy.data.worlds.new('IBL test world')
    world.sun_threshold = 0.0
    scene.world = world
    background = world.node_tree.nodes.get('Background')
    background.inputs['Color'].default_value = (0.08, 0.6, 0.16, 1.0)
    background.inputs['Strength'].default_value = 0.0

    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        dark = render_panels(scene, directory / 'dark.exr')
        for name, rgb in dark.items():
            assert_black(f'{name} with zero world strength', rgb)

        background.inputs['Strength'].default_value = 1.0
        colored = render_panels(scene, directory / 'colored.exr')
        for name in IBL_NODES:
            rgb = colored[name]
            red, green, blue = rgb
            assert green > 0.03 and green > 2 * max(red, blue), f'{name} did not sample the green world: {rgb}'

        background.inputs['Strength'].default_value = 0.0
        sun = bpy.data.lights.new('Direct light', type='SUN')
        sun.energy = 3.0
        light = bpy.data.objects.new(sun.name, sun)
        scene.collection.objects.link(light)
        direct = render_panels(scene, directory / 'direct.exr')
        assert min(direct[CONTROL]) > 0.1, f'Sun did not illuminate the control: {direct[CONTROL]}'
        for name in IBL_NODES:
            assert_black(f'{name} with zero world strength and direct sun', direct[name])

        bpy.data.objects.remove(light, do_unlink=True)
        background.inputs['Strength'].default_value = 1.0
        check_directional_world(scene, background, shaders, directory)

    print(f'EEVEE IBL passed: zero world={dark}; colored world={colored}; sun only={direct}')


if __name__ == '__main__':
    main()
