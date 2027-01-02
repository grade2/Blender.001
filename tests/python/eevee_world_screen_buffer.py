# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check same-sample EEVEE world screen buffer reads."""

import tempfile
from pathlib import Path

import bpy

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.world = bpy.data.worlds.new('Screen buffer')
tree = scene.world.node_tree
tree.nodes.clear()
writer = tree.nodes.new('ShaderNodeSetScreenBuffer')
reader = tree.nodes.new('ShaderNodeReadScreenBuffer')
reader.buffer_name = writer.buffer_name = 'Field'
writer.resolution_scale = 'HALF'
writer.format = 'RGBA32F'
reader.interpolation = 'Closest'
reader.inputs['Pixel Offset'].default_value = (1, 0, 0)


def render(label, expected, x=8, y=4):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'screen.exr'
        scene.render.filepath = str(path)
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        try:
            start = (y * image.size[0] + x) * 4
            actual = tuple(image.pixels[start:start + 3])
        finally:
            bpy.data.images.remove(image)
    print(f'{label}: {actual}', flush=True)
    assert all(abs(a - b) < 0.003 for a, b in zip(actual, expected)), (label, actual, expected)


assert writer.resolution_scale == 'HALF' and not writer.cache_probe
writer.cache_probe = True
for scale in ('QUARTER', 'FULL', 'EIGHTH', 'HALF'):
    writer.resolution_scale = scale
    assert writer.cache_probe and writer.resolution_scale == scale
writer.cache_probe = False
assert writer.resolution_scale == 'HALF'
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
link(new('ShaderNodeTexCoord').outputs['Window'], writer.inputs['Color'])
link(reader.outputs['Color'], color)
# The camera is 32x16. The writer is 16x8, sampled at texel centers.
render('neighbor', (5.5 / 16, 2.5 / 8, 0))
render('right edge', (15.5 / 16, 2.5 / 8, 0), x=31)
reader.inputs['Pixel Offset'].default_value = (0, -1, 0)
render('vertical', (4.5 / 16, 1.5 / 8, 0))
link(reader.outputs['Resolution'], color)
render('resolution', (16, 8, 0))
link(reader.outputs['Pixel Size'], color)
render('pixel size', (1 / 16, 1 / 8, 0))

uv = new('ShaderNodeCombineXYZ')
uv.inputs[0].default_value = 0.25
uv.inputs[1].default_value = 0.5
other = new('ShaderNodeReadScreenBuffer')
other.buffer_name = reader.buffer_name
other.interpolation = 'Linear'
link(uv.outputs[0], other.inputs['UV'])
mix = new('ShaderNodeCombineXYZ')
link(reader.outputs['Value'], mix.inputs[0])
link(other.outputs['Value'], mix.inputs[1])
link(other.outputs['Valid'], mix.inputs[2])
link(mix.outputs[0], color)
render('two reads and explicit UV', (4.5 / 16, 0.25, 1))
dynamic = new('ShaderNodeVectorMath')
dynamic.operation = 'SCALE'
dynamic.inputs['Scale'].default_value = 0.5
link(new('ShaderNodeTexCoord').outputs['Window'], dynamic.inputs[0])
link(dynamic.outputs[0], other.inputs['UV'])
render('dynamic', (4.5 / 16, 0.1328125, 1))
other.buffer_name = 'Missing'
render('unmatched name', (4.5 / 16, 0, 0))

scene.render.resolution_x = 33
scene.render.resolution_y = 17
writer.resolution_scale = 'QUARTER'
link(reader.outputs['Resolution'], color)
render('odd extent', (9, 5, 0))
scene.render.resolution_x = 32
scene.render.resolution_y = 16
writer.data_type = 'VECTOR'
writer.inputs['Vector'].default_value = (2, 0.5, 0.25)
link(reader.outputs['Vector'], color)
for fmt in ('RG16F', 'RG32F', 'RGBA16F'):
    writer.format = fmt
    render(fmt, (2, 0.5, 0.25 if fmt == 'RGBA16F' else 0))
writer.data_type = 'FLOAT'
writer.inputs['Value'].default_value = 3.25
for fmt in ('R16F', 'R32F'):
    writer.format = fmt
    render(fmt, (3.25, 0, 0))



def repeat_sum(source, iterations):
    start = new('GeometryNodeRepeatInput')
    end = new('GeometryNodeRepeatOutput')
    assert start.pair_with_output(end)
    end.repeat_items.clear()
    end.repeat_items.new('FLOAT', 'Sum')
    start.inputs['Iterations'].default_value = iterations
    add = new('ShaderNodeMath')
    add.operation = 'ADD'
    link(start.outputs['Sum'], add.inputs[0])
    link(source, add.inputs[1])
    link(add.outputs[0], end.inputs['Sum'])
    return end.outputs['Sum']


writer.resolution_scale = 'FULL'
step = new('ShaderNodeValue')
step.outputs[0].default_value = 0.125
link(repeat_sum(step.outputs[0], 3), writer.inputs['Value'])
link(repeat_sum(reader.outputs['Value'], 2), color)
render('repeat producer and consumer', (0.75, 0.75, 0.75))

link(reader.outputs['Valid'], mix.inputs[1])
link(mix.outputs[0], color)
duplicate = new('ShaderNodeSetScreenBuffer')
render('unused writer', (0.375, 1, 0))
duplicate.buffer_name = writer.buffer_name
render('duplicate writer', (0, 0, 0))
tree.nodes.remove(duplicate)
link(reader.outputs['Value'], writer.inputs['Value'])
render('feedback', (0, 0, 0))
tree.nodes.remove(writer)
render('missing writer', (0, 0, 0))
print('EEVEE World Screen Buffer passed')
