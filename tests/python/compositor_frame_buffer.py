# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import bpy


def setup_scene(directory, write_type):
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.samples = 1
    scene.render.compositor_device = 'CPU'
    scene.render.use_multiview = False
    scene.render.resolution_x = 16
    scene.render.resolution_y = 16
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.filepath = str(directory / 'frame_')
    scene.frame_start = 1
    scene.frame_end = 3

    tree = bpy.data.node_groups.new('Frame Buffer Test', 'CompositorNodeTree')
    scene.compositor_effects.clear()
    scene.compositor_effects.new('History Test').node_group = tree
    tree.interface.new_socket(name='Image', in_out='OUTPUT', socket_type='NodeSocketColor')
    output = tree.nodes.new('NodeGroupOutput')

    read = tree.nodes.new('CompositorNodeReadFrameBuffer')
    read.buffer_name = 'history'
    read.data_type = 'FLOAT'
    write = tree.nodes.new('CompositorNodeSetFrameBuffer')
    write.buffer_name = 'history'
    write.data_type = write_type

    value = tree.nodes.new('ShaderNodeValue')
    value.outputs[0].driver_add('default_value').driver.expression = 'frame'
    tree.links.new(value.outputs[0], write.inputs['Value'])

    scale = tree.nodes.new('ShaderNodeMath')
    scale.operation = 'MULTIPLY'
    scale.inputs[1].default_value = 0.25
    tree.links.new(write.outputs['Value'], scale.inputs[0])

    add = tree.nodes.new('ShaderNodeMath')
    add.operation = 'ADD'
    tree.links.new(read.outputs['Value'], add.inputs[0])
    tree.links.new(scale.outputs[0], add.inputs[1])
    tree.links.new(add.outputs[0], output.inputs['Image'])

    return scene


def check_frame(directory, frame, expected, suffix=''):
    image = bpy.data.images.load(str(directory / f'frame_{frame:04}{suffix}.exr'))
    try:
        actual = image.pixels[0]
        assert math.isclose(actual, expected, abs_tol=0.002), (frame, actual, expected)
    finally:
        bpy.data.images.remove(image)


def test_previous_frame(directory, write_type):
    directory.mkdir()
    setup_scene(directory, write_type)
    bpy.ops.render.render(animation=True)
    for frame, expected in enumerate((0.25, 1.5, 2.75), start=1):
        check_frame(directory, frame, expected)


def test_image_history(directory, device):
    directory.mkdir()
    scene = setup_scene(directory, 'FLOAT')
    scene.frame_end = 2
    scene.render.compositor_device = device
    tree = scene.compositor_effects[0].node_group
    write = next(node for node in tree.nodes if node.bl_idname == 'CompositorNodeSetFrameBuffer')
    image_node = tree.nodes.new('CompositorNodeImage')
    image = bpy.data.images.new('Frame Buffer Pixels', width=16, height=16, float_buffer=True)
    image.pixels.foreach_set([0.25, 0.25, 0.25, 1.0] * 256)
    image.update()
    image_node.image = image
    tree.links.new(image_node.outputs['Image'], write.inputs['Value'])
    bpy.ops.render.render(animation=True)
    check_frame(directory, 1, 0.0625)
    check_frame(directory, 2, 0.3125)


def test_multiview(directory):
    directory.mkdir()
    scene = setup_scene(directory, 'FLOAT')
    scene.frame_end = 2
    scene.render.use_multiview = True
    scene.render.image_settings.views_format = 'INDIVIDUAL'
    tree = scene.compositor_effects[0].node_group
    write = next(node for node in tree.nodes if node.bl_idname == 'CompositorNodeSetFrameBuffer')
    switch = tree.nodes.new('CompositorNodeSwitchView')
    values = {'left': 0.25, 'right': 0.75}
    for name, value in values.items():
        switch.inputs[name].default_value = (value, value, value, 1.0)
    tree.links.new(switch.outputs['Image'], write.inputs['Value'])
    bpy.ops.render.render(animation=True)
    for name, value in values.items():
        suffix = scene.render.views[name].file_suffix
        check_frame(directory, 1, value * 0.25, suffix)
        check_frame(directory, 2, value * 1.25, suffix)


def test_restart(directory):
    directory.mkdir()
    output = directory / 'output'
    output.mkdir()
    temporary = directory / 'temp'
    temporary.mkdir()
    setup_scene(output, 'FLOAT')
    blend = directory / 'checkpoint.blend'
    bpy.ops.wm.save_as_mainfile(filepath=str(blend))
    environment = dict(os.environ, BLENDER_COMPOSITOR_FRAME_BUFFER_CHECKPOINT='restart-test')
    for name in ('TEMP', 'TMP', 'TMPDIR'):
        environment[name] = str(temporary)

    def run(expression, expected_exit, before_load=None):
        args = [bpy.app.binary_path, '--background', '--factory-startup', '--python-exit-code', '1']
        if before_load:
            args += ['--python-expr', before_load]
        args += [str(blend), '--python-expr', expression]
        process = subprocess.run(args, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        assert process.returncode == expected_exit, process.stdout.decode(errors='replace')

    run(
        'import bpy, os; bpy.app.handlers.render_post.append(lambda scene: os._exit(91)); '
        'bpy.ops.render.render(animation=True)',
        91,
    )
    check_frame(output, 1, 0.25)
    checkpoint, = temporary.glob('blender-compositor-frame-buffer-*.bin')
    data = checkpoint.read_bytes()
    resume = ('import bpy; scene = bpy.context.scene; scene.frame_start = scene.frame_end = 2; '
              'bpy.ops.render.render(animation=True)')
    blocked_output = output / 'frame_0002.exr'
    blocked_output.mkdir()
    try:
        run(
            'import bpy, os; scene = bpy.context.scene; scene.frame_start = scene.frame_end = 2; '
            'bpy.app.handlers.render_cancel.append(lambda scene: os._exit(92)); '
            'bpy.ops.render.render(animation=True)',
            92,
        )
        assert checkpoint.read_bytes() == data, 'Failed output replaced the previous checkpoint'
    finally:
        blocked_output.rmdir()

    run(resume, 0, 'import bpy; [bpy.data.objects.new(str(i), None) for i in range(64)]')
    check_frame(output, 2, 1.5)
    assert not checkpoint.exists(), checkpoint

    checkpoint.write_bytes(data[:len(data) // 2])
    run(resume, 0)
    check_frame(output, 2, 0.5)
    assert not checkpoint.exists(), checkpoint


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        args = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
        if '--gpu' in args:
            test_image_history(directory / 'gpu', 'GPU')
        else:
            for write_type in ('FLOAT', 'INT'):
                test_previous_frame(directory / write_type, write_type)
            test_image_history(directory / 'cpu', 'CPU')
            test_multiview(directory / 'stereo')
            test_restart(directory / 'restart')
