# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
from pathlib import Path
import sys
import tempfile

import bpy


def setup(group, directory, device, missing=None, spatial=False, clamp=0.0):
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.samples = 1
    scene.render.compositor_device = device
    scene.render.resolution_x = scene.render.resolution_y = 16
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.filepath = str(directory / 'frame_')
    scene.frame_start, scene.frame_end = 1, 4

    tree = bpy.data.node_groups.new('TAA Chain Tail Test', 'CompositorNodeTree')
    scene.compositor_effects.clear()
    scene.compositor_effects.new('Chain Tail').node_group = tree
    tree.interface.new_socket(name='Image', in_out='OUTPUT', socket_type='NodeSocketColor')
    output = tree.nodes.new('NodeGroupOutput')
    taa = tree.nodes.new('CompositorNodeGroup')
    taa.node_tree = group
    tree.links.new(taa.outputs['Image'], output.inputs['Image'])

    def image_socket(name, pixels):
        image = bpy.data.images.new(name, width=16, height=16, float_buffer=True)
        image.pixels.foreach_set(pixels)
        image.update()
        source = tree.nodes.new('CompositorNodeImage')
        source.image = image
        return source.outputs['Image']

    black = image_socket('Black Test Image', [0.0, 0.0, 0.0, 1.0] * 256)

    def connect_image_value(socket, expression, source=black):
        add = tree.nodes.new('ShaderNodeMath')
        add.operation = 'ADD'
        tree.links.new(source, add.inputs[0])
        add.inputs[1].driver_add('default_value').driver.expression = expression
        tree.links.new(add.outputs[0], taa.inputs[socket])

    source = black
    if spatial:
        source = image_socket('Horizontal Ramp', [
            channel for _y in range(16) for x in range(16) for channel in (x / 16,) * 3 + (1.0,)
        ])
    connect_image_value('Image', '0.2 if frame == 1 else 0.6 if frame == 2 else 0.8 if frame == 3 else 0.3', source)
    if missing != 'Depth':
        connect_image_value('Depth', '1.0 if frame < 3 else 2.0')
    if missing != 'Motion Vectors':
        motion = image_socket('Motion +2 px', [2.0, 0.0, 0.0, 1.0] * 256) if spatial else black
        tree.links.new(motion, taa.inputs['Motion Vectors'])
    taa.inputs['History Weight'].default_value = 0.5
    taa.inputs['Depth Threshold'].default_value = 0.01
    taa.inputs['Color Clamp'].default_value = clamp
    taa.inputs['Reset History'].driver_add('default_value').driver.expression = 'frame == 4'


def main(asset, device):
    with bpy.data.libraries.load(str(asset), link=False) as (source, target):
        assert 'Temporal Anti-Aliasing' in source.node_groups, source.node_groups
        target.node_groups = ['Temporal Anti-Aliasing']
    group, = target.node_groups
    assert group.asset_data is not None
    with tempfile.TemporaryDirectory() as temporary:
        cases = {
            'complete': ({}, (0.2, 0.4, 0.8, 0.3)),
            'missing_motion': ({'missing': 'Motion Vectors'}, (0.2, 0.6, 0.8, 0.3)),
            'missing_depth': ({'missing': 'Depth'}, (0.2, 0.6, 0.8, 0.3)),
            'motion': ({'spatial': True}, (0.7, 0.9625, 1.3, 0.8)),
            'motion_clamped': ({'spatial': True, 'clamp': 1.0}, (0.7, 1.06875, 1.3, 0.8)),
        }
        for name, (settings, expected) in cases.items():
            directory = Path(temporary) / name
            directory.mkdir()
            setup(group, directory, device, **settings)
            bpy.ops.render.render(animation=True)
            for frame, reference in enumerate(expected, start=1):
                output = bpy.data.images.load(str(directory / f'frame_{frame:04}.exr'))
                try:
                    pixel = output.pixels[(8 * 16 + 8) * 4]
                    assert math.isclose(pixel, reference, abs_tol=0.003), (name, frame, pixel, reference)
                finally:
                    bpy.data.images.remove(output)
    print(f'TAA chain-tail regression passed ({device})', flush=True)


if __name__ == '__main__':
    args = sys.argv[sys.argv.index('--') + 1:]
    main(Path(args[0]), args[1] if len(args) > 1 else 'CPU')
