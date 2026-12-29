# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check World Sun Direction updates in one persistent EEVEE viewport.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math

import bpy
import gpu
import numpy as np


WIDTH, HEIGHT = 128, 64


def make_world(scene):
    light = bpy.data.lights.new('Direction only', type='SUN')
    light.energy = 0.0
    sun = bpy.data.objects.new(light.name, light)
    scene.collection.objects.link(sun)

    world = bpy.data.worlds.new('Sun direction as RGB')
    world.sun_threshold = 0.0
    scene.world = world
    tree = world.node_tree
    direction = tree.nodes.new('ShaderNodeWorldSunDirection')
    direction.object = sun
    background = tree.nodes['Background']
    tree.links.new(direction.outputs['Direction'], background.inputs['Color'])
    return sun, background.inputs['Strength']


def make_panel(scene):
    material = bpy.data.materials.new('IBL Diffuse readback')
    nodes = material.node_tree.nodes
    links = material.node_tree.links
    nodes.clear()
    ibl = nodes.new('ShaderNodeIBLDiffuse')
    # Neither test direction has a Y component. Mark the panel in green so a
    # missing surface cannot pass by sampling the background a second time.
    marker = nodes.new('ShaderNodeVectorMath')
    marker.operation = 'ADD'
    marker.inputs[1].default_value = (0.0, 0.25, 0.0)
    links.new(ibl.outputs['Color'], marker.inputs[0])
    emission = nodes.new('ShaderNodeEmission')
    links.new(marker.outputs['Vector'], emission.inputs['Color'])
    output = nodes.new('ShaderNodeOutputMaterial')
    links.new(emission.outputs[0], output.inputs['Surface'])

    mesh = bpy.data.meshes.new(material.name)
    mesh.from_pydata([(0.25, -0.75, 0), (1.75, -0.75, 0), (1.75, 0.75, 0), (0.25, 0.75, 0)],
                     [], [(0, 1, 2, 3)])
    mesh.materials.append(material)
    scene.collection.objects.link(bpy.data.objects.new(mesh.name, mesh))


def check_samples(initial, rotated, restored, dimmed, refreshed):
    # A uniform world gives the same diffuse response in each color channel.
    # Measure its gain rather than assuming a particular probe normalization.
    gain = initial[1, 2]
    if not np.isfinite(gain) or gain < 0.1:
        raise AssertionError(f'No blue world irradiance on the IBL panel: {initial}')
    blue = np.array([[0, 0, 1], [0, 0.25, gain]])
    red = blue[:, ::-1]
    np.testing.assert_allclose(initial, blue, atol=0.01, err_msg='Initial +Z')
    np.testing.assert_allclose(restored, blue, atol=0.01, err_msg='Rotation back to +Z')
    np.testing.assert_allclose(refreshed, red, atol=0.01, err_msg='Refreshed +X')
    np.testing.assert_allclose(dimmed, red * (0.5, 1, 1), atol=0.01, err_msg='Half strength +X')
    np.testing.assert_allclose(rotated, refreshed, atol=0.01, err_msg='Rotation alone vs. World refresh')


def check_multiple_suns(scene, sun, strength, capture, gain):
    tree = scene.world.node_tree
    a = next(n for n in tree.nodes if n.bl_idname == 'ShaderNodeWorldSunDirection')
    b = tree.nodes.new(a.bl_idname)
    other = bpy.data.objects.new('Second Sun', sun.data)
    scene.collection.objects.link(other)
    b.object = other
    scale = tree.nodes.new('ShaderNodeVectorMath')
    scale.operation = 'SCALE'
    scale.inputs['Scale'].default_value = 0.25
    tree.links.new(b.outputs[0], scale.inputs[0])
    add = tree.nodes.new('ShaderNodeVectorMath')
    add.operation = 'ADD'
    tree.links.new(a.outputs[0], add.inputs[0])
    tree.links.new(scale.outputs[0], add.inputs[1])
    tree.links.new(add.outputs[0], tree.nodes['Background'].inputs['Color'])
    strength.default_value = 0.5

    def check(label, x, z):
        expected = [[x, 0, z], [gain * x, 0.25, gain * z]]
        np.testing.assert_allclose(capture(label), expected, atol=0.01, err_msg=label)

    check('Two Suns', 0.5, 0.125)
    other.rotation_euler.y = math.pi / 2
    check('Move B', 0.625, 0)
    sun.rotation_euler.y = 0
    check('Move A', 0.125, 0.5)
    bpy.data.objects.remove(other, do_unlink=True)
    check('Delete B', 0, 0.5)


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    gpu.init()
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.film_transparent = False
    scene.eevee.taa_samples = 1
    scene.eevee.use_raytracing = False
    sun, strength = make_world(scene)
    make_panel(scene)

    camera = bpy.data.cameras.new('Panel camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = 4.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)
    scene.camera.location.z = 5.0
    depsgraph = bpy.context.evaluated_depsgraph_get()
    view = scene.camera.matrix_world.inverted()
    projection = scene.camera.calc_matrix_camera(depsgraph, x=WIDTH, y=HEIGHT)
    area = next(a for a in bpy.context.screen.areas if a.type == 'VIEW_3D')
    region = next(r for r in area.regions if r.type == 'WINDOW')
    space = area.spaces.active
    space.overlay.show_overlays = False
    space.shading.type = 'RENDERED'
    space.shading.use_scene_world_render = True
    layer = bpy.context.view_layer
    offscreen = gpu.types.GPUOffScreen(WIDTH, HEIGHT, format='RGBA16F')

    def capture(label):
        layer.update()
        for _ in range(4):
            offscreen.draw_view3d(scene, layer, space, region, view, projection, do_color_management=False)
        with offscreen.bind():
            framebuffer = gpu.state.active_framebuffer_get()
            pixels = framebuffer.read_color(0, 0, WIDTH, HEIGHT, 4, 0, 'FLOAT')
            rgb = np.asarray(pixels, dtype=np.float32).reshape(HEIGHT, WIDTH, 4)[:, :, :3]
            world = rgb[16:48, 16:48].mean(axis=(0, 1))
            panel = rgb[16:48, 80:112].mean(axis=(0, 1))
        print(f'{label}: world={world}, IBL + green marker={panel}', flush=True)
        return np.array([world, panel])

    try:
        # Keep the frame, viewport and node trees untouched across both rotations.
        initial = capture('Initial +Z')
        sun.rotation_euler.y = math.pi / 2
        rotated = capture('Rotated +X')
        sun.rotation_euler.y = 0.0
        restored = capture('Restored +Z')

        # Force an independent probe capture through a real World parameter change.
        sun.rotation_euler.y = math.pi / 2
        strength.default_value = 0.5
        dimmed = capture('Half strength +X')
        strength.default_value = 1.0
        refreshed = capture('Refreshed +X')
        check_samples(initial, rotated, restored, dimmed, refreshed)
        check_multiple_suns(scene, sun, strength, capture, initial[1, 2])
    finally:
        offscreen.free()

    print('EEVEE World Sun Direction viewport passed')


if __name__ == '__main__':
    main()
