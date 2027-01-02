# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Render a separable binomial kernel with nested EEVEE World screen buffers."""

import tempfile
from pathlib import Path

import bpy
import numpy as np

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.world = bpy.data.worlds.new('Screen buffer')
tree = scene.world.node_tree
tree.nodes.clear()
scene.eevee.taa_render_samples = 1
scene.render.resolution_x = 32
scene.render.resolution_y = 16
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = 'OPEN_EXR'
scene.render.film_transparent = False
scene.camera = bpy.data.objects.new('Camera', bpy.data.cameras.new('Camera'))
scene.collection.objects.link(scene.camera)
new = tree.nodes.new
link = tree.links.new
background = new('ShaderNodeBackground')
link(background.outputs[0], new('ShaderNodeOutputWorld').inputs['Surface'])
color = background.inputs['Color']


def render(label):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'field.exr'
        scene.render.filepath = str(path)
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        try:
            rgb = np.array(image.pixels[:]).reshape(16, 32, 4)[:, :, :3]
        finally:
            bpy.data.images.remove(image)
    print(label, rgb[4, 8], flush=True)
    return rgb


def writer(name, fmt='R32F', scale='FULL'):
    node = new('ShaderNodeSetScreenBuffer')
    node.buffer_name = name
    node.data_type = 'FLOAT'
    node.format = fmt
    node.resolution_scale = scale
    return node.inputs['Value']


def read(name, x=0, y=0):
    node = new('ShaderNodeReadScreenBuffer')
    node.buffer_name = name
    node.interpolation = 'Closest'
    node.inputs['Pixel Offset'].default_value = (x, y, 0)
    return node.outputs


def math_node(op, a, b):
    node = new('ShaderNodeMath')
    node.operation = op
    link(a, node.inputs[0])
    if isinstance(b, float):
        node.inputs[1].default_value = b
    else:
        link(b, node.inputs[1])
    return node.outputs[0]


def blur(name, dx, dy):
    sides = math_node('ADD', read(name, -dx, -dy)['Value'], read(name, dx, dy)['Value'])
    center = math_node('MULTIPLY', read(name)['Value'], 2.0)
    return math_node('MULTIPLY', math_node('ADD', sides, center), 0.25)


# Deliberately create writers in reverse order. Only the last one is read by the surface.
result = read('Vertical')
link(result['Value'], color)
vertical = writer('Vertical')
link(blur('Horizontal', 0, 1), vertical)
horizontal = writer('Horizontal', 'R16F')
link(blur('Source', 1, 0), horizontal)
source = writer('Source')
coords = new('ShaderNodeSeparateXYZ')
link(new('ShaderNodeTexCoord').outputs['Window'], coords.inputs[0])
x = math_node('COMPARE', coords.outputs[0], 8.5 / 32)
y = math_node('COMPARE', coords.outputs[1], 4.5 / 16)
for axis in (x, y):
    axis.node.inputs[2].default_value = 0.001
impulse = math_node('MULTIPLY', x, y)
link(impulse, source)
link(impulse, color)
point = np.zeros((16, 32))
point[4, 8] = 1
np.testing.assert_allclose(render('input impulse')[:, :, 0], point, atol=0.001)
link(result['Value'], color)
expected = np.zeros((16, 32))
expected[3:6, 7:10] = np.outer([1, 2, 1], [1, 2, 1]) / 16
np.testing.assert_allclose(render('separable')[:, :, 0], expected, atol=0.001)

# Read the intermediate stages again at the end: they must not have been recycled.
channels = new('ShaderNodeCombineXYZ')
link(read('Source')['Value'], channels.inputs[0])
link(read('Horizontal')['Value'], channels.inputs[1])
link(result['Value'], channels.inputs[2])
link(channels.outputs[0], color)
stages = np.zeros((16, 32, 3))
stages[4, 8, 0] = 1
stages[4, 7:10, 1] = [0.25, 0.5, 0.25]
stages[:, :, 2] = expected
np.testing.assert_allclose(render('shared intermediate'), stages, atol=0.001)

# Form a diamond: feed both filtered branches from Source and combine in a fourth pass.
link(blur('Source', 0, 1), writer('Column'))
link(math_node('ADD', read('Column')['Value'], read('Horizontal')['Value']), writer('Join'))
link(read('Join')['Value'], color)
cross = stages[:, :, 1].copy()
cross[3:6, 8] += [0.25, 0.5, 0.25]
np.testing.assert_allclose(render('diamond')[:, :, 0], cross, atol=0.001)

# A name cycle that is not reachable from the surface must not affect a valid chain.
link(read('Vertical')['Value'], horizontal)
link(read('Source')['Value'], color)
np.testing.assert_allclose(render('unused cycle')[:, :, 0], stages[:, :, 0], atol=0.001)
link(result['Valid'], color)
np.testing.assert_allclose(render('indirect cycle'), 0, atol=0.001)

# A cyclic branch must not disable a separate valid buffer in the same output.
link(result['Valid'], channels.inputs[1])
link(channels.outputs[0], color)
independent = np.zeros_like(stages)
independent[:, :, 0] = stages[:, :, 0]
np.testing.assert_allclose(render('isolated cycle'), independent, atol=0.001)

# Each read uses the producing texture's texel size, even inside a smaller pass.
link(coords.outputs[0], writer('Half', 'R16F', 'HALF'))
link(read('Half', 1)['Value'], writer('Quarter', 'R32F', 'QUARTER'))
link(read('Quarter', 1)['Value'], color)
np.testing.assert_allclose(render('mixed sizes')[4, 8], [8.5 / 16] * 3, atol=0.001)
print('EEVEE World screen buffer chain passed')
