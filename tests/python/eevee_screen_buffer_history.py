# SPDX-FileCopyrightText: 2027 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE screen buffer history across animation frames, not individual samples."""

import tempfile
from pathlib import Path

import bpy
import numpy as np

WIDTH, HEIGHT = 64, 16


def setup():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 4
    scene.render.resolution_x = WIDTH
    scene.render.resolution_y = HEIGHT
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.film_transparent = False
    scene.frame_start, scene.frame_end = 1, 3
    camera = bpy.data.cameras.new('Camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = WIDTH
    scene.camera = bpy.data.objects.new('Camera', camera)
    scene.collection.objects.link(scene.camera)
    scene.camera.location = (WIDTH / 2, HEIGHT / 2, 10)
    return scene


def strip(x, method='DITHERED'):
    # Three 16-pixel strips, leaving the last quarter of the image for the world.
    material = bpy.data.materials.new('Strip')
    material.surface_render_method = method
    mesh = bpy.data.meshes.new('Strip')
    mesh.from_pydata([(x, 0, 0), (x + 16, 0, 0), (x + 16, HEIGHT, 0), (x, HEIGHT, 0)], [], [(0, 1, 2, 3)])
    mesh.materials.append(material)
    bpy.context.scene.collection.objects.link(bpy.data.objects.new('Strip', mesh))
    tree = material.node_tree
    tree.nodes.clear()
    emission = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(emission.outputs[0], tree.nodes.new('ShaderNodeOutputMaterial').inputs['Surface'])
    return tree, emission.inputs['Color']


def read(tree, source, dx=0):
    node = tree.nodes.new('ShaderNodeReadScreenBuffer')
    assert node.frame_source == 'CURRENT'
    node.frame_source = source
    node.buffer_name = 'History'
    node.interpolation = 'Closest'
    node.inputs['Pixel Offset'].default_value = (dx, 0, 0)
    return node.outputs


def writer(tree):
    node = tree.nodes.new('ShaderNodeSetScreenBuffer')
    node.buffer_name = 'History'
    return node


def feedback(tree, operation, initial):
    previous = read(tree, 'PREVIOUS')
    math = tree.nodes.new('ShaderNodeMath')
    math.operation = operation
    math.inputs[0].default_value = initial
    tree.links.new(previous['Value'], math.inputs[1])
    tree.links.new(math.outputs[0], writer(tree).inputs['Color'])
    return previous, math.outputs[0]


def combine(tree, color, *channels):
    rgb = tree.nodes.new('ShaderNodeCombineXYZ')
    for channel, socket in zip(channels, rgb.inputs):
        tree.links.new(channel, socket)
    tree.links.new(rgb.outputs[0], color)


def test_history():
    scene = setup()
    # No CURRENT reader: the writer must still run and 1 - previous is not a cycle.
    tree, color = strip(0)
    previous, inverted = feedback(tree, 'SUBTRACT', 1.0)
    combine(tree, color, inverted, previous['Value'], previous['Valid'])

    # Read both versions of the same buffer. Looking left must not see the first
    # material's history even though its writer has the same name.
    tree, color = strip(16)
    previous, _ = feedback(tree, 'ADD', 0.25)
    current = read(tree, 'CURRENT')
    neighbor = read(tree, 'PREVIOUS', -16)
    combine(tree, color, current['Value'], previous['Value'], neighbor['Value'])

    # A missing history has zero dimensions and pixel size, not a 1x1 fallback.
    tree, color = strip(32, 'BLENDED')
    source = writer(tree)
    source.resolution_scale = 'HALF'
    source.inputs['Color'].default_value = (0.625, 0.25, 0.5, 1.0)
    previous = read(tree, 'PREVIOUS')
    channels = []
    for name in ('Vector', 'Resolution', 'Pixel Size'):
        separate = tree.nodes.new('ShaderNodeSeparateXYZ')
        tree.links.new(previous[name], separate.inputs[0])
        channels.append(separate.outputs['X'])
    combine(tree, color, *channels)

    scene.world = bpy.data.worlds.new('World')
    tree = scene.world.node_tree
    tree.nodes.clear()
    background = tree.nodes.new('ShaderNodeBackground')
    tree.links.new(background.outputs[0], tree.nodes.new('ShaderNodeOutputWorld').inputs['Surface'])
    previous, _ = feedback(tree, 'ADD', 0.125)
    tree.links.new(previous['Color'], background.inputs['Color'])

    with tempfile.TemporaryDirectory() as directory:
        scene.render.filepath = str(Path(directory) / 'history_')
        result = bpy.ops.render.render(animation=True)
        assert result == {'FINISHED'}, result
        for frame in (1, 2, 3):
            image = bpy.data.images.load(scene.render.frame_path(frame=frame))
            try:
                pixels = np.array(image.pixels[:]).reshape(HEIGHT, WIDTH, 4)
            finally:
                bpy.data.images.remove(image)
            # All four samples of a frame must see the same previous texture.
            expected = [(frame % 2, (frame - 1) % 2, int(frame > 1)),
                        (frame * 0.25, (frame - 1) * 0.25, 0),
                        (0.625, WIDTH // 2, 2 / WIDTH) if frame > 1 else (0, 0, 0),
                        ((frame - 1) * 0.125,) * 3]
            np.testing.assert_allclose(pixels[8, [8, 24, 40, 56], :3], expected, atol=0.001,
                                       err_msg=f'Frame {frame}: feedback, mixed, half resolution, world')


def test_temporal_chain():
    scene = setup()
    tree, color = strip(0)
    # A = previous(B) + 1/8; B = current(A) + 1/4. The history edge must
    # keep B alive without preventing A from running first.
    def component(name, source):
        outputs = read(tree, source)
        outputs[0].node.buffer_name = name
        return outputs['Value']

    def store(name, value, increment):
        node = writer(tree)
        node.buffer_name = name
        node.data_type = 'FLOAT'
        node.format = 'R16F'
        add = tree.nodes.new('ShaderNodeMath')
        add.operation = 'ADD'
        add.inputs[0].default_value = increment
        tree.links.new(value, add.inputs[1])
        tree.links.new(add.outputs[0], node.inputs['Value'])

    store('A', component('B', 'PREVIOUS'), 0.125)
    store('B', component('A', 'CURRENT'), 0.25)
    combine(tree, color, component('A', 'CURRENT'), component('A', 'PREVIOUS'), component('B', 'PREVIOUS'))

    # Invalid current feedback and a missing previous writer cannot spoil the valid branch.
    tree, color = strip(16)
    store('Cycle', component('Cycle', 'CURRENT'), 0.5)
    store('Independent', component('Missing', 'PREVIOUS'), 0.75)
    combine(tree, color, component('Cycle', 'CURRENT'), component('Cycle', 'PREVIOUS'),
            component('Independent', 'PREVIOUS'))

    scene.world = bpy.data.worlds.new('Inverting world')
    tree = scene.world.node_tree
    tree.nodes.clear()
    background = tree.nodes.new('ShaderNodeBackground')
    tree.links.new(background.outputs[0], tree.nodes.new('ShaderNodeOutputWorld').inputs['Surface'])
    previous, inverted = feedback(tree, 'SUBTRACT', 1.0)
    combine(tree, background.inputs['Color'], inverted, previous['Valid'], previous['Value'])

    with tempfile.TemporaryDirectory() as directory:
        scene.render.filepath = str(Path(directory) / 'chain_')
        for start, end, step in ((1, 3, 1), (4, 6, 2)):
            # The second job starts on the next frame, but must not inherit the first job.
            scene.frame_start, scene.frame_end = start, end
            scene.frame_step = step
            assert bpy.ops.render.render(animation=True) == {'FINISHED'}
            for frame in range(start, end + 1, step):
                n = frame - start if step == 1 else 0
                image = bpy.data.images.load(scene.render.frame_path(frame=frame))
                try:
                    pixels = np.array(image.pixels[:]).reshape(HEIGHT, WIDTH, 4)
                finally:
                    bpy.data.images.remove(image)
                expected = [(0.125 + 0.375 * n, 0.375 * n - 0.25 if n else 0, 0.375 * n),
                            (0, 0, 0.75 if n else 0),
                            (1 - n % 2, int(n > 0), n % 2)]
                np.testing.assert_allclose(pixels[8, [8, 24, 56], :3], expected, atol=0.001,
                                           err_msg=f'Frame {frame}, step {step}: temporal dependency and reset')


if __name__ == '__main__':
    test_history()
    test_temporal_chain()
    print('EEVEE screen buffer history passed')
