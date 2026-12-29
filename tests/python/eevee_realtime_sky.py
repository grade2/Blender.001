# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE Realtime Sky Texture: sample linear radiance at fixed view directions."""

import math
import tempfile
from pathlib import Path

import bpy
from mathutils import Vector


def sample():
    with tempfile.TemporaryDirectory() as temp_dir:
        path = Path(temp_dir) / 'sky.exr'
        scene.render.filepath = str(path)
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        try:
            rgba = image.pixels[:]
            assert all(math.isfinite(v) for v in rgba), 'Non-finite sky radiance'
            return Vector(rgba[0:3])
        finally:
            bpy.data.images.remove(image)


bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.eevee.taa_render_samples = 1
scene.render.resolution_x = scene.render.resolution_y = 8
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = 'OPEN_EXR'
bpy.ops.object.camera_add()
scene.camera = bpy.context.object
scene.world = bpy.data.worlds.new('Sky')
tree = scene.world.node_tree
tree.nodes.clear()
add = tree.nodes.new
link = tree.links.new
sky = add('ShaderNodeTexRealtimeSky')
for disc in (True, False):
    sky.sun_disc = disc
    for name in ('Vector', 'Sun Direction'):
        assert sky.inputs[name].enabled
background = add('ShaderNodeBackground')
link(sky.outputs['Color'], background.inputs['Color'])
link(background.outputs[0], add('ShaderNodeOutputWorld').inputs['Surface'])
view = add("ShaderNodeCombineXYZ")
view.inputs['Z'].default_value = 1.0
link(view.outputs[0], sky.inputs['Vector'])
sky.sun_elevation = math.pi / 2
noon = sample()
assert noon.z > noon.x > 0.0, noon
sky.aerosol_density = 5.0
hazy = sample()
assert (hazy - noon).length > noon.length * 0.01, (hazy, noon)
sky.aerosol_density = 1.0
sun = bpy.data.objects.new('Sun', bpy.data.lights.new('Sun', 'SUN'))
scene.collection.objects.link(sun)
direction = add('ShaderNodeWorldSunDirection')
direction.object = sun
link(direction.outputs[0], sky.inputs['Sun Direction'])
sky.sun_elevation = 0.1
sky.sun_disc = True
disc = sample()
assert disc.length > 10.0 * noon.length, (disc, noon)
sun.rotation_euler.y = math.pi / 2
horizon = sample()
assert horizon.length < noon.length, (horizon, noon)
turn = add('ShaderNodeVectorRotate')
turn.rotation_type = 'Y_AXIS'
turn.inputs['Angle'].default_value = -math.pi / 2
link(direction.outputs[0], turn.inputs['Vector'])
link(turn.outputs[0], sky.inputs['Sun Direction'])
assert sample().length > 10.0 * noon.length


def check_close(result, expected):
    assert (result - expected).length < max(0.002, 0.005 * expected.length), (result, expected)


# The evaluated lamp, a zero vector and an unlinked socket must agree with the saved angles.
sky.sun_disc = False
sky.sun_elevation = math.pi / 2
check_close(sample(), noon)
turn.inputs["Angle"].default_value = 0.0
direction.object = None
check_close(sample(), noon)
link(direction.outputs[0], sky.inputs["Sun Direction"])
check_close(sample(), noon)
direction.object = sun
sun.rotation_euler.y = math.pi
night = sample()
assert night.length < 0.01 * noon.length, night
sun.rotation_euler.y = 0.0
sky.air_density = sky.aerosol_density = sky.ozone_density = 0.0
assert sample().length < 0.001
sky.air_density = sky.aerosol_density = sky.ozone_density = 1.0

# Tangent rays at sea level sample sky, not an interpolation with black ground.
sky.altitude = 0
view.inputs["X"].default_value = 1.0
view.inputs["Z"].default_value = 0.0
tangent = sample()
assert tangent.length > 0.1
view.inputs["Z"].default_value = -1e-5
assert sample().length < 0.001
view.inputs["Z"].default_value = 1e-5
check_close(sample(), tangent)
link(turn.outputs[0], sky.inputs["Sun Direction"])
view.inputs["Z"].default_value = 0.0
check_close(sample(), tangent)
link(direction.outputs[0], sky.inputs["Sun Direction"])
sky.altitude = 100.0
view.inputs["X"].default_value = 0.0
view.inputs["Z"].default_value = 1.0

# Two different table sets in the same material, including a grouped sky.
group = bpy.data.node_groups.new("Haze", "ShaderNodeTree")
group.interface.new_socket(name="Sky", in_out="OUTPUT", socket_type="NodeSocketColor")
second = group.nodes.new(sky.bl_idname)
second.sun_disc = False
second.sun_elevation = math.pi / 2
second.aerosol_density = 5.0
zenith = group.nodes.new("ShaderNodeCombineXYZ")
zenith.inputs["Z"].default_value = 1.0
group.links.new(zenith.outputs[0], second.inputs["Vector"])
group.links.new(second.outputs[0], group.nodes.new("NodeGroupOutput").inputs[0])
instance = add("ShaderNodeGroup")
instance.node_tree = group
mix = add("ShaderNodeMixRGB")
mix.inputs[0].default_value = 0.25
link(sky.outputs[0], mix.inputs[1])
link(instance.outputs[0], mix.inputs[2])
link(mix.outputs[0], background.inputs[0])
expected = 0.75 * noon + 0.25 * hazy
check_close(sample(), expected)
with tempfile.TemporaryDirectory() as temp_dir:
    path = str(Path(temp_dir) / "skies.blend")
    assert bpy.ops.wm.save_as_mainfile(filepath=path, copy=True) == {"FINISHED"}
    assert bpy.ops.wm.open_mainfile(filepath=path, load_ui=False) == {"FINISHED"}
    scene = bpy.context.scene
    check_close(sample(), expected)


# Reusing the same group in an object material cannot access world-only lookup tables.
bpy.ops.mesh.primitive_plane_add(size=10.0, location=(0, 0, -1))
material = bpy.data.materials.new("World group outside World")
bpy.context.object.data.materials.append(material)
tree = material.node_tree
instance = tree.nodes.new("ShaderNodeGroup")
instance.node_tree = bpy.data.node_groups["Haze"]
emission = tree.nodes.new("ShaderNodeEmission")
tree.links.new(instance.outputs[0], emission.inputs[0])
tree.links.new(emission.outputs[0], tree.nodes["Material Output"].inputs[0])
assert sample().length < 0.001
print('Realtime Sky Texture: PASS')
