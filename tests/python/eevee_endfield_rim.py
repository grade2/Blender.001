# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

import math
from pathlib import Path
import sys
import tempfile

import bpy


path = Path(sys.argv[sys.argv.index('--') + 1]).resolve()
name = 'Endfield Character Rim Light'
bpy.ops.wm.read_factory_settings(use_empty=True)
with bpy.data.libraries.load(str(path), assets_only=True) as (source, target):
    assert name in source.node_groups
    target.node_groups = [name]
group, = target.node_groups
assert group.bl_idname == 'ShaderNodeTree'
assert all(link.is_valid for link in group.links)
assert {'ShaderNodeLightInfo', 'ShaderNodeLightEvaluation', 'ShaderNodeLightAccumulation'} <= {
    node.bl_idname for node in group.nodes}
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.eevee.taa_render_samples = 8
scene.render.resolution_x = scene.render.resolution_y = 96
scene.render.film_transparent = True
scene.render.image_settings.file_format = 'OPEN_EXR'
scene.render.image_settings.color_mode = 'RGBA'
scene.world = bpy.data.worlds.new('Black')
scene.world.use_nodes = True
scene.world.node_tree.nodes.get('Background').inputs['Strength'].default_value = 0
bpy.ops.mesh.primitive_uv_sphere_add(segments=64, ring_count=32)
sphere = bpy.context.object
for poly in sphere.data.polygons:
    poly.use_smooth = True
material = bpy.data.materials.new('Rim test')
material.use_nodes = True
sphere.data.materials.append(material)
tree = material.node_tree
tree.nodes.clear()
node = tree.nodes.new('ShaderNodeGroup')
node.node_tree = group
output = tree.nodes.new('ShaderNodeOutputMaterial')
tree.links.new(node.outputs['Rim Shader'], output.inputs['Surface'])
node.inputs['Width'].default_value = 0.75
light = bpy.data.lights.new('Test sun', 'SUN')
sun = bpy.data.objects.new('Test sun', light)
scene.collection.objects.link(sun)
camera = bpy.data.cameras.new('Camera')
camera.type = 'ORTHO'
camera.ortho_scale = 2.5
scene.camera = bpy.data.objects.new('Camera', camera)
scene.collection.objects.link(scene.camera)
scene.camera.location.z = 5


def measure(filename):
    scene.render.filepath = str(filename)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(filename))
    pixels = image.pixels[:]
    bpy.data.images.remove(image)
    bins = [[0.0] * 3, [0.0] * 3]
    for y in range(96):
        for x in range(96):
            i = 4 * (y * 96 + x)
            rgb = pixels[i:i + 3]
            assert all(math.isfinite(c) for c in rgb)
            for j, c in enumerate(rgb):
                bins[x >= 48][j] += c
    return bins


with tempfile.TemporaryDirectory() as temp:
    f = Path(temp) / 'test.exr'
    sun.rotation_euler.y = math.radians(75)
    light.color = (1.0, 0.0, 0.0)
    light.energy = 3
    red = measure(f)
    assert red[1][0] > 1 and red[1][0] > 5 * red[0][0], red
    assert abs(red[1][2]) < 0.01, red
    sun.rotation_euler.y = math.radians(-75)
    light.color = (0.0, 0.0, 1.0)
    blue = measure(f)
    assert blue[0][2] > 1 and blue[0][2] > 5 * blue[1][2], blue
    node.inputs['Strength'].default_value = 0
    off = measure(f)
    assert all(abs(c) < 0.01 for side in off for c in side), off
print('Endfield rim passed:', red, blue, off)
