# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check opt-in world-space irradiance using headless Vulkan.

Run with system Python and a Vulkan-capable Blender:
  python tests/python/eevee_world_irradiance.py --blender /path/to/blender
"""

import argparse
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ENV_VAR = 'BLENDER_EEVEE_WORLD_IRRADIANCE'
RECEIVER = 'eevee_irradiance_receiver'
OCCLUDER = 'eevee_irradiance_occluder'
EMISSION = 'eevee_irradiance_emission'
SIZE = 64


def make_box(name, location, scale):
    import bpy

    bpy.ops.mesh.primitive_cube_add(size=2, location=location)
    obj = bpy.context.object
    obj.name = name
    obj.scale = scale
    return obj


def make_scene(*, legacy=True):
    import bpy

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 8
    scene.eevee.use_raytracing = False
    scene.render.resolution_x = scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'
    scene.world = bpy.data.worlds.new('Black world')
    scene.world.node_tree.nodes['Background'].inputs['Strength'].default_value = 0.0

    # A flat mesh bounding box spans three 0.5-unit grid intervals along X and Y.
    bpy.ops.mesh.primitive_plane_add(size=1.5)
    receiver = bpy.context.object
    receiver.name = 'Diffuse receiver'
    if legacy:
        receiver[RECEIVER] = True
    material = bpy.data.materials.new('White diffuse')
    material.use_nodes = True
    tree = material.node_tree
    tree.nodes.clear()
    diffuse = tree.nodes.new('ShaderNodeBsdfDiffuse')
    diffuse.inputs['Color'].default_value = (1.0, 1.0, 1.0, 1.0)
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(diffuse.outputs['BSDF'], output.inputs['Surface'])
    receiver.data.materials.append(material)

    # Both boxes stay outside the top-down camera frame.
    blocker = make_box('Offscreen blocker', (1.25, 0, 1.5), (0.25, 3.0, 2.25))
    emitter = make_box('Offscreen emitter', (2.25, 0, 1.75), (0.25, 2.0, 1.5))
    if legacy:
        blocker[OCCLUDER] = False
        emitter[EMISSION] = [8.0, 0.0, 0.0]
    bpy.ops.object.camera_add(location=(0, 0, 6), rotation=(0, 0, 0))
    scene.camera = bpy.context.object
    scene.camera.data.type = 'ORTHO'
    scene.camera.data.ortho_scale = 1.75
    return scene, receiver, blocker, emitter


def add_reflection_control():
    import bpy

    # The tilted mirror reflects the green box into a patch away from the diffuse sample.
    bpy.ops.mesh.primitive_plane_add(size=0.4, location=(-0.45, -0.55, 0.15), rotation=(0, math.pi / 6, 0))
    mirror = bpy.context.object
    mirror.name = 'Screen-traced mirror'
    target = make_box('Onscreen reflection target', (0.25, -0.55, 0.44), (0.24, 0.20, 0.10))
    for obj, shader_type, inputs in (
            (mirror, 'ShaderNodeBsdfGlossy', {'Roughness': 0.0}),
            (target, 'ShaderNodeEmission', {'Color': (0.0, 1.0, 0.0, 1.0), 'Strength': 4.0}),
    ):
        material = bpy.data.materials.new(obj.name)
        material.use_nodes = True
        tree = material.node_tree
        tree.nodes.clear()
        shader = tree.nodes.new(shader_type)
        for name, value in inputs.items():
            shader.inputs[name].default_value = value
        output = tree.nodes.new('ShaderNodeOutputMaterial')
        tree.links.new(shader.outputs[0], output.inputs['Surface'])
        obj.data.materials.append(material)


def render_receiver(scene, path, *, reflection=False):
    import bpy

    scene.render.filepath = str(path)
    result = bpy.ops.render.render(write_still=True)
    assert result == {'FINISHED'}, f'{path.stem}: render failed: {result}'
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        pixels = image.pixels[:]
        assert pixels[3] < 0.01, f'{path.stem}: expected transparent background outside the receiver'

        def patch_mean(name, center_x, center_y, radius):
            total = [0.0, 0.0, 0.0]
            for y in range(center_y - radius, center_y + radius):
                for x in range(center_x - radius, center_x + radius):
                    offset = (y * SIZE + x) * 4
                    rgb = pixels[offset:offset + 3]
                    assert pixels[offset + 3] > 0.99, f'{path.stem}: patch missed the opaque {name}'
                    assert all(map(math.isfinite, rgb)), f'{path.stem}: non-finite pixel: {rgb}'
                    for channel, value in enumerate(rgb):
                        total[channel] += value
            mean = tuple(value / (2 * radius)**2 for value in total)
            print(f'{path.stem}: mean {name} RGB = {mean}', flush=True)
            return mean

        diffuse = patch_mean('receiver', SIZE // 2, SIZE // 2, 8)
        if reflection:
            # Center of the mirror at (-0.45, -0.55) in the 1.75-unit orthographic frame.
            return diffuse, patch_mean('mirror', 16, 12, 3)
        return diffuse
    finally:
        bpy.data.images.remove(image)


def assert_black(name, rgb):
    assert all(abs(value) < 1e-4 for value in rgb), f'{name}: expected black, got {rgb}'


def check_raytracing_coexistence(directory, irradiance_enabled):
    scene, _, _, _ = make_scene()
    add_reflection_control()
    diffuse_off, mirror_off = render_receiver(scene, directory / 'raytracing_off.exr', reflection=True)
    assert_black('mirror without ray tracing', mirror_off)

    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = 'SCREEN'
    scene.eevee.use_fast_gi = False
    scene.eevee.ray_tracing_options.resolution_scale = '1'
    diffuse, mirror = render_receiver(scene, directory / 'raytracing_on.exr', reflection=True)
    assert mirror[1] > 0.1 and max(abs(mirror[0]), abs(mirror[2])) < 0.1 * mirror[1], (
        f'Screen tracing did not reflect the green target: {mirror_off} -> {mirror}'
    )
    # Screen tracing can add green from the target to the diffuse patch. The red
    # channel isolates the contribution of the offscreen world-irradiance emitter.
    if irradiance_enabled:
        assert diffuse_off[0] > 1e-3, f'Expected red irradiance without ray tracing: {diffuse_off}'
        assert math.isclose(diffuse[0], diffuse_off[0], rel_tol=0.1), (
            f'Ray tracing changed world irradiance on the diffuse receiver: {diffuse_off} -> {diffuse}'
        )
    else:
        assert abs(diffuse[0]) < 1e-4, f'Disabled world irradiance contributed red: {diffuse}'


def check_material_emission(directory):
    import bpy

    scene, _, blocker, emitter = make_scene()
    del emitter[EMISSION]
    material = bpy.data.materials.new('Native offscreen emission')
    tree = material.node_tree
    tree.nodes.clear()
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    emission = tree.nodes.new('ShaderNodeEmission')
    emission.inputs['Color'].default_value = (1.0, 0.0, 0.0, 1.0)
    emission.inputs['Strength'].default_value = 8.0
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    emitter.data.materials.append(material)
    scene.eevee.use_raytracing = True
    scene.eevee.use_fast_gi = False
    red = render_receiver(scene, directory / 'material_red.exr')
    assert red[0] > 0.1 and max(abs(red[1]), abs(red[2])) < 0.1 * red[0], (
        f'Native offscreen emission did not reach the receiver: {red}'
    )
    blocker[OCCLUDER] = True
    blocker.update_tag()
    assert_black('blocked material emission', render_receiver(scene, directory / 'material_blocked.exr'))
    blocker[OCCLUDER] = False
    blocker.update_tag()
    emission.inputs['Strength'].default_value = 0.0
    assert_black('zero material emission', render_receiver(scene, directory / 'material_zero.exr'))

    # Only the near (-X) face can emit toward the receiver. Moving the same
    # material to the far face should leave it hidden behind the opaque box.
    emission.inputs['Strength'].default_value = 8.0
    emitter.data.materials.clear()
    emitter.data.materials.append(bpy.data.materials.new('Opaque non-emitter'))
    emitter.data.materials.append(material)
    near = next(face for face in emitter.data.polygons if face.normal.x < -0.99)
    far = next(face for face in emitter.data.polygons if face.normal.x > 0.99)
    near.material_index = 1
    red = render_receiver(scene, directory / 'material_near_face.exr')
    assert red[0] > 0.01 and max(abs(red[1]), abs(red[2])) < 0.1 * red[0], (
        f'Native emission from the near face did not reach the receiver: {red}'
    )
    near.material_index = 0
    far.material_index = 1
    assert_black('hidden emissive face', render_receiver(scene, directory / 'material_far_face.exr'))


def check_image_texture_emission(directory):
    import bpy

    scene, _, _, emitter = make_scene()
    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = 'SCREEN'
    scene.eevee.use_fast_gi = False
    del emitter[EMISSION]

    image = bpy.data.images.new('Red and blue swatches', width=2, height=1, float_buffer=True)
    image.colorspace_settings.name = 'Non-Color'
    image.pixels[:] = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0)
    image.update()
    material = bpy.data.materials.new('UV image emission')
    tree = material.node_tree
    tree.nodes.clear()
    texture = tree.nodes.new('ShaderNodeTexImage')
    texture.image = image
    texture.interpolation = 'Linear'
    emission = tree.nodes.new('ShaderNodeEmission')
    emission.inputs['Strength'].default_value = 8.0
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(texture.outputs['Color'], emission.inputs['Color'])
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    emitter.data.materials.append(material)

    # With Vector unlinked, the Image Texture samples the active render UV map.
    # Keep the image and node tree fixed and change only the UVs between renders.
    uv = emitter.data.uv_layers.active.uv
    def check_uv_colors(label):
        colors = []
        for name, u in (('red', 0.25), ('blue', 0.75)):
            uv.foreach_set('vector', (u, 0.5) * len(uv))
            emitter.data.update()
            colors.append(render_receiver(scene, directory / f'{label}_{name}.exr'))
        for channel, rgb in zip((0, 2), colors):
            other = max(abs(rgb[i]) for i in range(3) if i != channel)
            assert rgb[channel] > 0.01 and other < 0.1 * rgb[channel], (label, colors)

    check_uv_colors('uv_image')
    principled = tree.nodes.new('ShaderNodeBsdfPrincipled')
    principled.inputs['Emission Strength'].default_value = 8.0
    tree.links.new(texture.outputs['Color'], principled.inputs['Emission Color'])
    tree.links.new(principled.outputs[0], output.inputs['Surface'])
    check_uv_colors('uv_principled_emission')


def add_folded_reflector(scene, *, legacy=True):
    import bpy

    # The vertical black face comes first, so neither a single object normal
    # nor the first material slot describes the downward-facing reflector.
    mesh = bpy.data.meshes.new('Folded reflector')
    mesh.from_pydata(
        [(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0), (-2, 2, 1), (2, 2, 1)],
        [], [(3, 4, 5, 2), (0, 3, 2, 1)],
    )
    reflector = bpy.data.objects.new('Folded reflector', mesh)
    scene.collection.objects.link(reflector)
    reflector.location = (0, 3.5, 5)
    if legacy:
        reflector[OCCLUDER] = True
    for name, value in (('Black diffuse', 0.0), ('White diffuse reflector', 1.0)):
        material = bpy.data.materials.new(name)
        tree = material.node_tree
        tree.nodes.clear()
        diffuse = tree.nodes.new('ShaderNodeBsdfDiffuse')
        diffuse.inputs['Color'].default_value = (value, value, value, 1.0)
        output = tree.nodes.new('ShaderNodeOutputMaterial')
        tree.links.new(diffuse.outputs[0], output.inputs['Surface'])
        mesh.materials.append(material)
    mesh.polygons[1].material_index = 1
    return reflector


def check_diffuse_bounce(directory):
    scene, _, blocker, emitter = make_scene()
    scene.eevee.use_raytracing = True
    scene.eevee.use_fast_gi = False
    blocker[OCCLUDER] = True
    blocker.location.z = 0.75
    blocker.scale.z = 1.5
    emitter[EMISSION] = [32.0, 0.0, 0.0]
    assert_black('direct path screened', render_receiver(scene, directory / 'bounce_direct_blocked.exr'))

    reflector = add_folded_reflector(scene)
    red = render_receiver(scene, directory / 'bounce_white.exr')
    assert red[0] > 0.001 and max(abs(red[1]), abs(red[2])) < 0.1 * red[0], (
        f'No red diffuse bounce behind the direct blocker: {red}'
    )
    reflector.data.polygons[1].material_index = 0
    assert_black('black reflector', render_receiver(scene, directory / 'bounce_black.exr'))


def check_sun_bounce(directory, irradiance_enabled):
    import bpy

    scene, _, blocker, emitter = make_scene()
    bpy.data.objects.remove(blocker, do_unlink=True)
    bpy.data.objects.remove(emitter, do_unlink=True)
    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = 'SCREEN'
    scene.eevee.use_fast_gi = False
    reflector = add_folded_reflector(scene)
    light = bpy.data.lights.new('Red Sun', 'SUN')
    light.color = (1.0, 0.0, 0.0)
    light.energy = 8.0
    sun = bpy.data.objects.new(light.name, light)
    scene.collection.objects.link(sun)
    # Rays travel up (+Z): the offscreen reflector's underside faces the Sun,
    # while the receiver's upward-facing surface cannot be lit directly.
    sun.rotation_euler.x = math.pi

    white = render_receiver(scene, directory / 'sun_white.exr')
    if irradiance_enabled:
        tree = reflector.data.materials[1].node_tree
        output = next(node for node in tree.nodes if node.type == 'OUTPUT_MATERIAL')
        principled = tree.nodes.new('ShaderNodeBsdfPrincipled')
        principled.inputs['Base Color'].default_value = (1.0, 1.0, 1.0, 1.0)
        tree.links.new(principled.outputs[0], output.inputs['Surface'])
        dielectric = render_receiver(scene, directory / 'sun_principled.exr')
        assert dielectric[0] > 0.9 * white[0], (white, dielectric)
        principled.inputs['Metallic'].default_value = 1.0
        assert_black('metallic diffuse bounce', render_receiver(scene, directory / 'sun_metal.exr'))
        principled.inputs['Metallic'].default_value = 0.0
        image = bpy.data.images.new('Diffuse swatches', width=2, height=1, float_buffer=True)
        image.colorspace_settings.name = 'Non-Color'
        image.pixels[:] = (1.0, 1.0, 1.0, 1.0, 0.0, 0.0, 0.0, 1.0)
        image.update()
        texture = tree.nodes.new('ShaderNodeTexImage')
        texture.image = image
        tree.links.new(texture.outputs['Color'], principled.inputs['Base Color'])
        uv = reflector.data.uv_layers.new().uv
        uv.foreach_set('vector', (0.25, 0.5) * len(uv))
        reflector.data.update()
        textured = render_receiver(scene, directory / 'sun_textured_white.exr')
        assert textured[0] > 0.9 * white[0], (white, textured)
        uv.foreach_set('vector', (0.75, 0.5) * len(uv))
        reflector.data.update()
        assert_black('textured black reflector', render_receiver(scene, directory / 'sun_textured_black.exr'))
    reflector.data.polygons[1].material_index = 0
    black = render_receiver(scene, directory / 'sun_black.exr')
    assert_black('Sun with black reflector', black)
    if irradiance_enabled:
        assert white[0] > 0.001 and max(abs(white[1]), abs(white[2])) < 0.1 * white[0], (
            f'No red Sun bounce with a white reflector: {black} -> {white}'
        )
    else:
        assert_black('Sun with white reflector and irradiance disabled', white)


def add_surface_material(obj, shader_type, **inputs):
    import bpy

    material = bpy.data.materials.new(obj.name)
    tree = material.node_tree
    tree.nodes.clear()
    shader = tree.nodes.new(shader_type)
    for name, value in inputs.items():
        shader.inputs[name].default_value = value
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(shader.outputs[0], output.inputs['Surface'])
    obj.data.materials.append(material)
    return shader


def assert_red(name, rgb):
    assert rgb[0] > 1e-3 and max(abs(rgb[1]), abs(rgb[2])) < 0.1 * rgb[0], (
        f'{name}: expected red indirect lighting, got {rgb}'
    )


def check_public_world_diffuse(directory):
    scene, _, blocker, emitter = make_scene(legacy=False)
    eevee = scene.eevee
    setting = eevee.bl_rna.properties['use_world_diffuse']
    assert setting.type == 'BOOLEAN', f'Expected boolean World Diffuse setting, got {setting.type}'
    assert not eevee.use_world_diffuse, 'World Diffuse must default to disabled'
    assert all(not obj.keys() for obj in scene.objects), 'Production fixtures must use ordinary objects'

    add_surface_material(emitter, 'ShaderNodeEmission', Color=(1.0, 0.0, 0.0, 1.0), Strength=8.0)
    add_surface_material(blocker, 'ShaderNodeBsdfDiffuse', Color=(0.0, 0.0, 0.0, 1.0))
    blocker.hide_render = True
    assert_black('World Diffuse default', render_receiver(scene, directory / 'public_default.exr'))

    eevee.use_world_diffuse = True
    red = render_receiver(scene, directory / 'public_emission.exr')
    assert_red('Untagged offscreen emitter', red)
    blocker.hide_render = False
    assert_black('Untagged opaque blocker', render_receiver(scene, directory / 'public_blocked.exr'))
    blocker.hide_render = True

    add_reflection_control()
    diffuse_off, mirror_off = render_receiver(scene, directory / 'public_screen_off.exr', reflection=True)
    # The onscreen target can contribute green through world-space diffuse too.
    assert diffuse_off[0] > 1e-3, f'Expected offscreen red with screen tracing disabled: {diffuse_off}'
    assert_black('mirror without screen tracing', mirror_off)

    eevee.use_raytracing = True
    eevee.ray_tracing_method = 'SCREEN'
    eevee.use_fast_gi = False
    eevee.ray_tracing_options.resolution_scale = '1'
    diffuse_on, mirror_on = render_receiver(scene, directory / 'public_screen_on.exr', reflection=True)
    assert math.isclose(diffuse_on[0], diffuse_off[0], rel_tol=0.1), (
        f'Screen tracing changed offscreen red irradiance: {diffuse_off} -> {diffuse_on}'
    )
    assert mirror_on[1] > 0.1 and max(abs(mirror_on[0]), abs(mirror_on[2])) < 0.1 * mirror_on[1], (
        f'World Diffuse interfered with the screen-traced green reflection: {mirror_off} -> {mirror_on}'
    )

    eevee.use_world_diffuse = False
    diffuse_disabled, mirror_disabled = render_receiver(scene, directory / 'public_disabled.exr', reflection=True)
    assert abs(diffuse_disabled[0]) < 1e-4, f'Disabled World Diffuse contributed red: {diffuse_disabled}'
    assert math.isclose(mirror_disabled[1], mirror_on[1], rel_tol=0.1), (
        f'Disabling World Diffuse changed the green screen reflection: {mirror_on} -> {mirror_disabled}'
    )


def check_public_light_bounce(directory):
    import bpy

    scene, _, blocker, emitter = make_scene(legacy=False)
    bpy.data.objects.remove(blocker, do_unlink=True)
    bpy.data.objects.remove(emitter, do_unlink=True)
    scene.eevee.use_world_diffuse = True
    reflector = add_folded_reflector(scene, legacy=False)

    for light_type in ('SUN', 'POINT', 'SPOT', 'AREA'):
        data = bpy.data.lights.new(f'Red {light_type.title()}', light_type)
        data.color = (1.0, 0.0, 0.0)
        data.energy = 8.0 if light_type == 'SUN' else 1000.0
        light = bpy.data.objects.new(data.name, data)
        scene.collection.objects.link(light)
        # The Sun points up, and local lights sit below the receiver and aim
        # up toward the offscreen reflector. The receiver faces away from all
        # of them, so light on it requires a bounce from the reflector.
        light.location = (0, 3.5, -1)
        light.rotation_euler.x = math.pi
        if light_type == 'SPOT':
            data.spot_size = math.radians(85.0)

        assert all(not obj.keys() for obj in scene.objects), 'Production fixtures must use ordinary objects'
        reflector.data.polygons[1].material_index = 1
        name = light_type.lower()
        white = render_receiver(scene, directory / f'public_{name}_white.exr')
        assert_red(f'{light_type} with white reflector', white)
        reflector.data.polygons[1].material_index = 0
        black = render_receiver(scene, directory / f'public_{name}_black.exr')
        assert_black(f'{light_type} with black reflector', black)
        bpy.data.objects.remove(light, do_unlink=True)
        bpy.data.lights.remove(data)


def check_public_area_light_sampling(directory):
    import bpy
    import numpy as np

    scene, ceiling, blocker, emitter = make_scene(legacy=False)
    for obj in (blocker, emitter):
        bpy.data.objects.remove(obj, do_unlink=True)
    ceiling.scale = (4 / 1.5, 4 / 1.5, 1.0)
    floor_z = 0.16
    bpy.ops.mesh.primitive_plane_add(size=6.0, location=(0.0, 0.0, floor_z))
    bpy.context.object.data.materials.append(ceiling.data.materials[0])

    size = 192
    scene.render.resolution_x = scene.render.resolution_y = size
    camera = scene.camera
    camera.data.ortho_scale = 3.0
    camera.data.clip_start = 0.01
    light_size = 3.5
    light_energy = 80.0

    def add_area(width, energy, location):
        data = bpy.data.lights.new('Floor Area', 'AREA')
        data.shape = 'SQUARE'
        data.size = width
        data.energy = energy
        light = bpy.data.objects.new(data.name, data)
        scene.collection.objects.link(light)
        light.location = location
        return light

    def render_patch(label):
        path = directory / f'{label}.exr'
        scene.render.filepath = str(path)
        result = bpy.ops.render.render(write_still=True)
        assert result == {'FINISHED'}, f'{label}: render failed: {result}'
        image = bpy.data.images.load(str(path))
        try:
            assert tuple(image.size) == (size, size) and image.channels == 4
            rgba = np.empty(size * size * 4, dtype=np.float32)
            image.pixels.foreach_get(rgba)
        finally:
            bpy.data.images.remove(image)
        patch = rgba.reshape(size, size, 4)[16:-16, 16:-16]
        assert np.all(np.isfinite(patch)) and np.min(patch[..., 3]) > 0.99, label
        return patch[..., :3].mean(axis=2)

    errors = []
    # Check an underside both on a probe slice and halfway between slices.
    for ceiling_z in (0.5, 0.75):
        ceiling.location.z = ceiling_z
        camera.location.z = (floor_z + ceiling_z) / 2
        camera.rotation_euler.x = math.pi
        light_z = floor_z + 0.65 * (ceiling_z - floor_z)
        large = add_area(light_size, light_energy, (0.0, 0.0, light_z))
        label = f'area_z{ceiling_z}'
        scene.eevee.use_world_diffuse = False
        dark = render_patch(f'{label}_disabled')
        camera.rotation_euler.x = 0.0
        direct = render_patch(f'{label}_floor')
        assert np.max(np.abs(dark)) < 1e-4, f'{label}: underside is directly lit'
        assert np.mean(direct) > 0.1, f'{label}: floor lacks direct lighting'

        camera.rotation_euler.x = math.pi
        scene.eevee.use_world_diffuse = True
        single = render_patch(f'{label}_single')
        bpy.data.objects.remove(large, do_unlink=True)

        # Subdivide the same emitter surface and preserve its total energy.
        # This reference resolves the nearby floor without four isolated hot spots.
        count = 5
        width = light_size / count
        tiles = [add_area(width, light_energy / count**2,
                          ((x + 0.5 - count / 2) * width, (y + 0.5 - count / 2) * width, light_z))
                 for x in range(count) for y in range(count)]
        reference = render_patch(f'{label}_tiled')
        for tile in tiles:
            bpy.data.objects.remove(tile, do_unlink=True)

        single_mean = float(np.mean(single))
        reference_mean = float(np.mean(reference))
        assert min(single_mean, reference_mean) > 0.1, f'{label}: missing Area light bounce'
        error = float(np.sqrt(np.mean((single - reference)**2)) / reference_mean)
        # Compare spatial variation separately, so brightness scaling cannot hide hot spots.
        pattern = float(np.sqrt(np.mean((single / single_mean - reference / reference_mean)**2)))
        print(f'{label}: off={np.max(np.abs(dark)):.4f}, direct={np.mean(direct):.4f}, '
              f'single={single_mean:.4f} (range {np.min(single):.4f}..{np.max(single):.4f}), '
              f'tiled={reference_mean:.4f}, relative RMS={error:.1%}, pattern RMS={pattern:.1%}', flush=True)
        errors.append((label, error, pattern))

    assert all(error < 0.20 and pattern < 0.20 for _, error, pattern in errors), (
        f'Area light bounce differs from tiled reference (relative RMS, pattern RMS): {errors}'
    )


def make_temporal_scene():
    scene, _, blocker, emitter = make_scene(legacy=False)
    blocker.hide_render = True
    scene.eevee.use_world_diffuse = True
    emission = add_surface_material(emitter, 'ShaderNodeEmission', Color=(1.0, 0.0, 0.0, 1.0), Strength=8.0)
    return scene, emitter, emission


def check_temporal_convergence(directory):
    scene, emitter, emission = make_temporal_scene()
    # Use a small solid angle so a single rotated ray batch has measurable variance.
    emitter.location = (2.25, 0.28, 1.38)
    emitter.scale = (0.12, 0.23, 0.21)
    emission.inputs['Strength'].default_value = 32.0
    frames = (3, 7, 11, 19, 29, 41)

    def measure(frame, samples, suffix=''):
        scene.frame_set(frame)
        scene.eevee.taa_render_samples = samples
        rgb = render_receiver(scene, directory / f'temporal_{samples}_{frame}{suffix}.exr')
        assert abs(rgb[1]) < 1e-4 and abs(rgb[2]) < 1e-4, rgb
        return rgb[0]

    early = [measure(frame, 1) for frame in frames]
    late = [measure(frame, 32) for frame in frames]
    repeat = measure(frames[0], 32, '_repeat')
    mean = sum(late) / len(late)
    assert mean > 1e-3, f'Temporal fixture lacks indirect illumination: {late}'
    assert math.isclose(repeat, late[0], rel_tol=0.01, abs_tol=1e-4), (repeat, late[0])

    def spread(values):
        average = sum(values) / len(values)
        return math.sqrt(sum((value - average)**2 for value in values) / len(values))

    early_spread, late_spread = spread(early), spread(late)
    print(f'Temporal cache RMS across frame seeds: one batch={early_spread}, 32 batches={late_spread}', flush=True)
    assert early_spread > 0.03 * mean and late_spread < 0.65 * early_spread, (early, late)


def check_temporal_reset(directory):
    from bpy_extras.anim_utils import action_get_channelbag_for_slot

    scene, _, emission = make_temporal_scene()
    scene.eevee.taa_render_samples = 16
    scene.eevee.motion_blur_steps = 2
    scene.render.use_motion_blur = True
    scene.render.motion_blur_position = 'CENTER'
    scene.render.motion_blur_shutter = 1.0
    scene.frame_set(2)

    color = emission.inputs['Color']
    red = render_receiver(scene, directory / 'temporal_reset_reference_red.exr')
    color.default_value = (0.0, 0.0, 1.0, 1.0)
    blue = render_receiver(scene, directory / 'temporal_reset_reference_blue.exr')
    assert_red('Stationary red shutter reference', red)
    assert blue[2] > 1e-3 and max(abs(blue[0]), abs(blue[1])) < 0.1 * blue[2], blue

    # Both states render within the same EEVEE Instance. The first shutter step
    # fills the cache with red and the second must not reuse those coefficients.
    color.default_value = (1.0, 0.0, 0.0, 1.0)
    assert color.keyframe_insert(data_path='default_value', frame=1)
    color.default_value = (0.0, 0.0, 1.0, 1.0)
    assert color.keyframe_insert(data_path='default_value', frame=2)
    animation = emission.id_data.animation_data
    channelbag = action_get_channelbag_for_slot(animation.action, animation.action_slot)
    for fcurve in channelbag.fcurves:
        for key in fcurve.keyframe_points:
            key.interpolation = 'CONSTANT'
    scene.frame_set(2)

    mixed = render_receiver(scene, directory / 'temporal_reset_red_to_blue.exr')
    expected = tuple((r + b) * 0.5 for r, b in zip(red, blue))
    for channel in (0, 2):
        assert math.isclose(mixed[channel], expected[channel], rel_tol=0.15), (mixed, expected)
    assert abs(mixed[1]) < 1e-4, mixed


def check_public_ibl_world_diffuse(directory):
    scene, receiver, blocker, emitter = make_scene(legacy=False)
    blocker.hide_render = True
    add_surface_material(emitter, 'ShaderNodeEmission', Color=(1.0, 0.0, 0.0, 1.0), Strength=8.0)
    scene.world.sun_threshold = 0.0
    background = scene.world.node_tree.nodes['Background']
    background.inputs['Color'].default_value = (0.0, 0.6, 0.0, 1.0)
    background.inputs['Strength'].default_value = 1.0

    # Read the node as emission, with no diffuse closure to which EEVEE can
    # automatically add world irradiance.
    tree = receiver.data.materials[0].node_tree
    tree.nodes.clear()
    ibl = tree.nodes.new('ShaderNodeIBLDiffuse')
    probe_output = ibl.outputs['Color']
    world_output = ibl.outputs['World Diffuse']
    assert probe_output.type == world_output.type == 'RGBA'
    emission = tree.nodes.new('ShaderNodeEmission')
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission.outputs[0], output.inputs['Surface'])

    def measure(source, label):
        tree.links.new(source, emission.inputs['Color'])
        return render_receiver(scene, directory / f'ibl_{label}.exr')

    probe_disabled = measure(probe_output, 'probe_disabled')
    assert probe_disabled[1] > 0.03 and max(abs(probe_disabled[0]), abs(probe_disabled[2])) < 1e-3, (
        probe_disabled
    )
    assert_black('IBL World Diffuse with the feature disabled', measure(world_output, 'world_disabled'))

    scene.eevee.use_world_diffuse = True
    world = measure(world_output, 'world_enabled')
    assert_red('IBL World Diffuse from an untagged offscreen emitter', world)
    probe_enabled = measure(probe_output, 'probe_enabled')
    assert all(math.isclose(a, b, abs_tol=1e-3) for a, b in zip(probe_enabled, probe_disabled)), (
        probe_enabled, probe_disabled
    )

    add = tree.nodes.new('ShaderNodeVectorMath')
    add.operation = 'ADD'
    tree.links.new(probe_output, add.inputs[0])
    tree.links.new(world_output, add.inputs[1])
    combined = measure(add.outputs['Vector'], 'both_enabled')
    expected = tuple(a + b for a, b in zip(probe_enabled, world))
    assert all(math.isclose(a, b, rel_tol=0.03, abs_tol=1e-3) for a, b in zip(combined, expected)), (
        combined, expected
    )
    scene.eevee.use_world_diffuse = False
    combined = measure(add.outputs['Vector'], 'both_disabled')
    assert all(math.isclose(a, b, abs_tol=1e-3) for a, b in zip(combined, probe_disabled)), (
        combined, probe_disabled
    )


def run_production_worker():
    assert ENV_VAR not in os.environ, f'Production fixture requires {ENV_VAR} to be unset'
    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        check_public_world_diffuse(directory)
        check_public_light_bounce(directory)
        check_public_area_light_sampling(directory)
        check_temporal_convergence(directory)
        check_temporal_reset(directory)
        check_public_ibl_world_diffuse(directory)


def run_worker():
    scene, receiver, blocker, emitter = make_scene()
    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        if os.environ.get(ENV_VAR) != '1':
            assert_black('disabled', render_receiver(scene, directory / 'disabled.exr'))
            check_raytracing_coexistence(directory, irradiance_enabled=False)
            check_sun_bounce(directory, irradiance_enabled=False)
            return

        emission_path = f'["{EMISSION}"]'
        assert emitter.keyframe_insert(data_path=emission_path, frame=1)
        emitter[EMISSION] = [0.0, 0.0, 8.0]
        assert emitter.keyframe_insert(data_path=emission_path, frame=2)
        scene.frame_set(1)
        red = render_receiver(scene, directory / 'red.exr')
        assert red[0] > 1e-3 and max(abs(red[1]), abs(red[2])) < 0.1 * red[0], (
            f'Offscreen emitter did not light the diffuse receiver in red: {red}'
        )

        blocker[OCCLUDER] = True
        blocker.update_tag()
        blocked = render_receiver(scene, directory / 'blocked.exr')
        assert max(map(abs, blocked)) < 0.4 * red[0], (
            f'Tagged blocker did not attenuate irradiance: {red} -> {blocked}'
        )

        blocker[OCCLUDER] = False
        blocker.update_tag()
        scene.frame_set(2)
        blue = render_receiver(scene, directory / 'blue.exr')
        assert blue[2] > 1e-3 and max(abs(blue[0]), abs(blue[1])) < 0.1 * blue[2], (
            f'Animated emission did not change irradiance from red to blue: {red} -> {blue}'
        )

        receiver[RECEIVER] = False
        receiver.update_tag()
        assert_black('untagged receiver', render_receiver(scene, directory / 'untagged.exr'))
        check_raytracing_coexistence(directory, irradiance_enabled=True)
        check_material_emission(directory)
        check_diffuse_bounce(directory)
        check_image_texture_emission(directory)
        check_sun_bounce(directory, irradiance_enabled=True)


def main():
    if sys.argv[-2:] == ['--', '--area-worker']:
        assert ENV_VAR not in os.environ, f'Public fixture requires {ENV_VAR} to be unset'
        with tempfile.TemporaryDirectory() as directory:
            check_public_area_light_sampling(Path(directory))
        return
    if sys.argv[-2:] == ['--', '--production-worker']:
        run_production_worker()
        return
    if sys.argv[-2:] == ['--', '--render-worker']:
        run_worker()
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True, help='Path to a Vulkan-capable Blender')
    args = parser.parse_args()
    command = [
        str(args.blender.resolve(strict=True)), '--background', '--factory-startup',
        '--gpu-backend', 'vulkan', '--debug-gpu-backend-no-fallback',
        '--python-exit-code', '1', '--python', str(Path(__file__).resolve()), '--', '--render-worker',
    ]
    # Use separate processes so the environment is already set at Blender startup.
    env = os.environ.copy()
    env.pop(ENV_VAR, None)
    subprocess.run([*command[:-1], '--production-worker'], env=env, check=True, timeout=300)
    subprocess.run(command, env=env, check=True, timeout=300)
    env[ENV_VAR] = '1'
    subprocess.run(command, env=env, check=True, timeout=300)
    print('EEVEE world irradiance regression passed.')


if __name__ == '__main__':
    main()
