# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Verify sky, diffuse and reflection changes in one persistent EEVEE world."""

import math
from pathlib import Path
import sys

import bpy
import gpu
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from eevee_ibl_nodes import make_panel


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    gpu.init()
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_samples = 1
    scene.eevee.use_raytracing = False
    scene.world = bpy.data.worlds.new('Dynamic sky')
    scene.world.sun_threshold = 0.0
    tree = scene.world.node_tree
    sun = bpy.data.objects.new('Sun', bpy.data.lights.new('Sun', 'SUN'))
    sun.data.energy = 0.0
    scene.collection.objects.link(sun)
    direction = tree.nodes.new('ShaderNodeWorldSunDirection')
    direction.object = sun
    sky = tree.nodes.new('ShaderNodeTexRealtimeSky')
    sky.sun_disc = False
    tree.links.new(direction.outputs[0], sky.inputs['Sun Direction'])
    tree.links.new(sky.outputs['Color'], tree.nodes['Background'].inputs['Color'])
    make_panel(scene, 'Diffuse', 0, 'ShaderNodeIBLDiffuse')
    make_panel(scene, 'Reflection', 2, 'ShaderNodeIBLReflection')
    # Point the background sample to the upper hemisphere, without changing panel normals.
    vector = tree.nodes.new('ShaderNodeCombineXYZ')
    vector.inputs['Z'].default_value = 1.0
    tree.links.new(vector.outputs[0], sky.inputs['Vector'])
    bpy.ops.object.camera_add(location=(0, 0, 5))
    camera = scene.camera = bpy.context.object
    camera.data.type = 'ORTHO'
    camera.data.ortho_scale = 6.0
    depsgraph = bpy.context.evaluated_depsgraph_get()
    view = camera.matrix_world.inverted()
    projection = camera.calc_matrix_camera(depsgraph, x=96, y=32)
    area = next(a for a in bpy.context.screen.areas if a.type == 'VIEW_3D')
    region = next(r for r in area.regions if r.type == 'WINDOW')
    space = area.spaces.active
    space.overlay.show_overlays = False
    space.shading.type = 'RENDERED'
    space.shading.use_scene_world_render = True
    layer = bpy.context.view_layer
    target = gpu.types.GPUOffScreen(96, 32, format='RGBA16F')

    def capture(label):
        layer.update()
        target.draw_view3d(scene, layer, space, region, view, projection, do_color_management=False)
        with target.bind():
            data = gpu.state.active_framebuffer_get().read_color(0, 0, 96, 32, 4, 0, 'FLOAT')
            rgb = np.asarray(data, dtype=np.float32).reshape(32, 96, 4)[16, (16, 48, 80), :3]
        print(label, rgb.tolist(), flush=True)
        assert np.isfinite(rgb).all(), label
        return rgb

    def check_change(before, after):
        delta = np.linalg.norm(after - before, axis=1)
        assert (delta > 0.01 * np.linalg.norm(before, axis=1)).all(), (before, after)

    try:
        for _ in range(6):
            capture('Warm-up')
        initial = capture('Noon')
        assert (initial[:, 2] > 0).all(), initial
        sun.rotation_euler.y = math.radians(86)
        low = capture('Low sun')
        check_change(initial, low)
        sun.rotation_euler.z = 1.0
        np.testing.assert_allclose(capture('Azimuth'), low, rtol=0.01, atol=0.001)
        sun.rotation_euler.y = 0.0
        np.testing.assert_allclose(capture('Noon again'), initial, rtol=0.01, atol=0.001)
        sky.aerosol_density = 4.0
        check_change(initial, capture('Haze'))
        sky.aerosol_density = 1.0
        np.testing.assert_allclose(capture('Clear'), initial, rtol=0.01, atol=0.001)
        sky.altitude = 3000.0
        check_change(initial, capture('Altitude'))
        sky.ground_albedo = 0.8
        capture('Albedo')
        sky.quality = 'STANDARD'
        capture('Lower resolution')

        # Two skies start with equal parameters. Only a second view table is needed
        # when one lamp moves away from the zenith.
        other = bpy.data.objects.new("Other Sun", sun.data)
        scene.collection.objects.link(other)
        other_dir = tree.nodes.new(direction.bl_idname)
        other_dir.object = other
        second = tree.nodes.new(sky.bl_idname)
        second.sun_disc = False
        second.ground_albedo = sky.ground_albedo
        second.altitude = sky.altitude
        second.quality = sky.quality
        tree.links.new(other_dir.outputs[0], second.inputs["Sun Direction"])
        tree.links.new(vector.outputs[0], second.inputs["Vector"])
        mix = tree.nodes.new("ShaderNodeMixRGB")
        mix.inputs[0].default_value = 0.5
        tree.links.new(sky.outputs[0], mix.inputs[1])
        tree.links.new(second.outputs[0], mix.inputs[2])
        tree.links.new(mix.outputs[0], tree.nodes["Background"].inputs[0])
        shared = capture("Equal suns")
        parent = bpy.data.objects.new("Pivot", None)
        scene.collection.objects.link(parent)
        other.parent = parent
        parent.rotation_euler.x = math.radians(80)
        check_change(shared, capture("Split suns"))
        parent.rotation_euler.x = 0
        np.testing.assert_allclose(capture("Shared again"), shared, rtol=0.01, atol=0.001)
    finally:
        target.free()
    print('Realtime Sky Texture viewport: PASS')


if __name__ == '__main__':
    main()
