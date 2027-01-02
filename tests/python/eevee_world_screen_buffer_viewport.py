# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Probe reuse must not freeze the visible world or sample a stale camera buffer."""

import runpy
from pathlib import Path

import bpy
import gpu
import numpy as np

helpers = runpy.run_path(str(Path(__file__).with_name('eevee_world_sun_direction_viewport.py')))
WIDTH, HEIGHT = helpers['WIDTH'], helpers['HEIGHT']


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    gpu.init()
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.film_transparent = False
    scene.eevee.taa_samples = 1
    scene.eevee.use_raytracing = False
    helpers['make_panel'](scene)
    scene.world = bpy.data.worlds.new('Screen buffer probe')
    scene.world.sun_threshold = 0.0
    tree = scene.world.node_tree
    writer = tree.nodes.new('ShaderNodeSetScreenBuffer')
    writer.cache_probe = True
    writer.resolution_scale = 'QUARTER'
    source = writer.inputs['Color']
    source.default_value = (0, 0, 1, 1)
    reader = tree.nodes.new('ShaderNodeReadScreenBuffer')
    tree.links.new(reader.outputs['Color'], tree.nodes['Background'].inputs['Color'])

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
        fresh = capture('Initial blue')
        gain = fresh[1, 2]
        assert gain > 0.1
        np.testing.assert_allclose(fresh, [[0, 0, 1], [0, 0.25, gain]], atol=0.01)
        source.default_value = (1, 0, 0, 1)
        cached = capture('Red sky, cached blue probe')
        np.testing.assert_allclose(cached, [[1, 0, 0], [0, 0.25, gain]], atol=0.01)
        writer.cache_probe = False
        live = capture('Red sky, refreshed probe')
        np.testing.assert_allclose(live, [[1, 0, 0], [gain, 0.25, 0]], atol=0.01)

        # A cached upstream writer controls the complete environment probe.
        second = tree.nodes.new('ShaderNodeSetScreenBuffer')
        second.buffer_name = 'Filtered'
        second.resolution_scale = 'HALF'
        tree.links.new(reader.outputs['Color'], second.inputs['Color'])
        final = tree.nodes.new('ShaderNodeReadScreenBuffer')
        final.buffer_name = second.buffer_name
        tree.links.new(final.outputs['Color'], tree.nodes['Background'].inputs['Color'])
        writer.cache_probe = True
        np.testing.assert_allclose(capture('Nested red'), live, atol=0.01)
        source.default_value = (0, 0, 1, 1)
        nested = capture('Nested blue sky, cached red probe')
        np.testing.assert_allclose(nested, [[0, 0, 1], [gain, 0.25, 0]], atol=0.01)
        writer.cache_probe = False
        np.testing.assert_allclose(capture('Refreshed nested blue'), fresh, atol=0.01)
    finally:
        offscreen.free()

    print('EEVEE World Screen Buffer viewport passed')


if __name__ == '__main__':
    main()
