# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

"""Run in background Blender with --factory-startup --python-exit-code 1."""

from pathlib import Path
import tempfile

import bpy
import numpy as np
from bpy_extras.object_utils import world_to_camera_view


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 64
    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = 'SCREEN'
    scene.render.resolution_x = scene.render.resolution_y = 128
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_depth = '32'
    scene.world = bpy.data.worlds.new('Black')
    scene.world.node_tree.nodes['Background'].inputs['Strength'].default_value = 0.0

    bpy.ops.object.camera_add(location=(0, -4, 3))
    camera = scene.camera = bpy.context.object
    camera.rotation_euler = (-camera.location).to_track_quat('-Z', 'Y').to_euler()
    camera.data.type = 'ORTHO'
    camera.data.ortho_scale = 2.4
    # Keep the reflector outside the probe's capture clip plane.
    bpy.ops.object.lightprobe_add(type='PLANE', location=(0, 0, 0.002))
    probe = bpy.context.object
    probe.scale = (4, 4, 4)
    probe.data.parallax_distance = 2.0

    bpy.ops.mesh.primitive_plane_add(size=6)
    mat = bpy.data.materials.new('Blended reflector')
    mat.surface_render_method = 'BLENDED'
    bpy.context.object.data.materials.append(mat)
    tree = mat.node_tree
    glossy = tree.nodes.new('ShaderNodeBsdfGlossy')
    glossy.inputs['Color'].default_value = (1, 1, 1, 1)
    surface = tree.nodes['Material Output'].inputs['Surface']
    tree.links.new(glossy.outputs[0], surface)

    # The mirror image projects to the center, but SSR cannot see the emitter.
    bpy.ops.mesh.primitive_cube_add(size=2, location=(0, 1.6, 1.2))
    emitter = bpy.context.object
    emitter.scale = (0.12, 0.12, 0.12)
    emission = bpy.data.materials.new('Green target')
    emitter.data.materials.append(emission)
    shader = emission.node_tree.nodes['Principled BSDF']
    shader.inputs['Emission Color'].default_value = (0, 1, 0, 1)
    shader.inputs['Emission Strength'].default_value = 4.0
    bpy.context.view_layer.update()
    assert world_to_camera_view(scene, camera, emitter.location).y > 1.1
    return scene, probe, glossy, surface


def measure(scene, directory, glossy, roughness, label):
    glossy.inputs['Roughness'].default_value = roughness
    path = directory / (label + '.exr')
    scene.render.filepath = str(path)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(path))
    try:
        rgba = np.array(image.pixels[:]).reshape(128, 128, 4)
    finally:
        bpy.data.images.remove(image)
    assert np.isfinite(rgba).all()
    green = np.maximum(0, rgba[:, :, 1] - rgba[:, :, 0])
    total = float(green.sum())
    # Energy outside the mirror footprint distinguishes blur from a scalar fade.
    spread = float(green[:, :55].sum() + green[:, 73:].sum()) / max(total, 1e-8)
    print(label, 'energy', total, 'spread', spread, flush=True)
    return total, spread


def main():
    scene, probe, glossy, surface = make_scene()
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        mirror, sharp = measure(scene, root, glossy, 0, 'mirror')
        low, _ = measure(scene, root, glossy, 0.05, 'low')
        mid, blurred = measure(scene, root, glossy, 0.103, 'mid')
        rough, wide = measure(scene, root, glossy, 0.2, 'rough')
        scene.eevee.use_raytracing = False
        planar, _ = measure(scene, root, glossy, 0.103, 'no_ssr')
        tree = glossy.id_data
        mix = tree.nodes.new('ShaderNodeMixShader')
        mix.inputs[0].default_value = 0.5
        tree.links.new(glossy.outputs[0], mix.inputs[1])
        tree.links.new(tree.nodes.new('ShaderNodeBsdfTransparent').outputs[0], mix.inputs[2])
        tree.links.new(mix.outputs[0], surface)
        half, _ = measure(scene, root, glossy, 0.103, 'half_alpha')
        probe.hide_render = True
        dark, _ = measure(scene, root, glossy, 0.103, 'no_probe')
    assert mirror > 10 and dark < 0.01, (mirror, dark)
    assert low > mirror * 0.8 and mid > mirror * 0.65 and rough > mirror * 0.4
    assert sharp < blurred < wide and wide > 0.1, (sharp, blurred, wide)
    assert abs(planar - mid) < 0.05 * mid and 0.4 * planar < half < 0.6 * planar


if __name__ == '__main__':
    main()
