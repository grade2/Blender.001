# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Vulkan/NGX smoke test for EEVEE final-render DLSS Ray Reconstruction.

Run with system Python against an NGX-enabled Blender on a supported NVIDIA GPU:
  python tests/python/eevee_dlss_rr.py --blender /path/to/blender --output-dir /path/to/new-dir
"""

import argparse
from pathlib import Path
import re
import subprocess
import sys


EXTENT = (640, 360)
EVALUATION = re.compile(r'DLSS RR render evaluated (\d+)x(\d+) -> (\d+)x(\d+) \(frame (\d+), reset ([01])\)')
CASES = ('rr_enabled', 'rr_default', 'dlss_disabled', 'rr_screen')
RR_FRAMES = {'rr_enabled': [1, 2, 3], 'rr_screen': [1, 2]}


def render_patch(scene, path, *, name='emitter', center=(0.5, 0.5)):
    import bpy
    import numpy as np

    scene.render.filepath = str(path)
    result = bpy.ops.render.render(write_still=True)
    assert result == {'FINISHED'}, f'{path.stem}: render failed: {result}'
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == EXTENT and image.channels == 4, (path, tuple(image.size), image.channels)
        width, height = EXTENT
        rgba = np.empty(width * height * 4, dtype=np.float32)
        image.pixels.foreach_get(rgba)
    finally:
        bpy.data.images.remove(image)
    # Sample within the surface, away from upscaled edges.
    x, y = int(center[0] * width), int(center[1] * height)
    patch = rgba.reshape(height, width, 4)[y - 8:y + 8, x - 8:x + 8]
    assert np.all(np.isfinite(patch)) and np.min(patch[..., 3]) > 0.99, path
    rgb = tuple(map(float, patch[..., :3].mean(axis=(0, 1))))
    print(f'{path.stem}: mean {name} RGB = {rgb}', flush=True)
    return rgb


def check_rr_setting(scene):
    eevee = scene.eevee
    setting = eevee.bl_rna.properties.get('use_dlss_ray_reconstruction')
    assert setting is not None, 'Missing scene.eevee.use_dlss_ray_reconstruction'
    assert setting.type == 'BOOLEAN' and setting.default is False, 'Expected RR to be a default-false boolean'
    assert eevee.use_dlss_ray_reconstruction is False, 'Ray Reconstruction must default to disabled'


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


def make_scene():
    import bpy

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 8
    scene.eevee.use_raytracing = False
    scene.render.resolution_x, scene.render.resolution_y = EXTENT
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'
    scene.world = bpy.data.worlds.new('Black world')
    scene.world.node_tree.nodes['Background'].inputs['Strength'].default_value = 0.0

    bpy.ops.object.camera_add(location=(0, 0, 6))
    scene.camera = bpy.context.object
    scene.camera.data.type = 'ORTHO'
    scene.camera.data.ortho_scale = 1.75 * EXTENT[0] / EXTENT[1]
    bpy.ops.mesh.primitive_plane_add(size=1.5)
    surface = bpy.context.object
    surface.name = 'Diffuse receiver'
    return scene, surface


def check_rr_screen(scene, surface, directory):
    import math

    import bpy
    from bpy_extras.object_utils import world_to_camera_view

    add_surface_material(surface, 'ShaderNodeBsdfDiffuse')
    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = 'SCREEN'
    scene.eevee.use_fast_gi = False
    scene.eevee.ray_tracing_options.resolution_scale = '1'
    # Tilt the mirror to reflect the green emitter into an otherwise dark patch.
    bpy.ops.mesh.primitive_plane_add(size=0.4, location=(-0.45, -0.55, 0.15), rotation=(0, math.pi / 6, 0))
    mirror = bpy.context.object
    mirror.name = 'Screen-traced mirror'
    add_surface_material(mirror, 'ShaderNodeBsdfGlossy', Roughness=0.0)
    bpy.ops.mesh.primitive_cube_add(size=2, location=(0.25, -0.55, 0.44))
    target = bpy.context.object
    target.name = 'Onscreen reflection target'
    target.scale = (0.24, 0.20, 0.10)
    add_surface_material(target, 'ShaderNodeEmission', Color=(0.0, 1.0, 0.0, 1.0), Strength=4.0)
    bpy.context.view_layer.update()
    center = world_to_camera_view(scene, scene.camera, mirror.matrix_world.translation)
    green = render_patch(scene, directory / 'rr_screen_on.exr', name='mirror', center=center)
    assert green[1] > 0.1 and max(abs(green[0]), abs(green[2])) < 0.1 * green[1], (
        f'Expected a green screen-traced reflection with RR enabled, got {green}'
    )

    scene.frame_set(2)
    scene.eevee.use_raytracing = False
    dark = render_patch(scene, directory / 'rr_screen_off.exr', name='mirror', center=center)
    assert max(map(abs, dark)) < 1e-4, f'Expected a black mirror with screen tracing disabled, got {dark}'


def render_worker(directory, case):
    import bpy

    scene, surface = make_scene()
    check_rr_setting(scene)
    scene.eevee.use_dlss_render = case != 'dlss_disabled'
    scene.eevee.dlss_render_quality = 'QUALITY'
    scene.frame_set(1)
    if case != 'rr_default':
        scene.eevee.use_dlss_ray_reconstruction = True
    if case == 'rr_screen':
        check_rr_screen(scene, surface, directory)
        return

    surface.name = 'HDR emitter'
    add_surface_material(surface, 'ShaderNodeEmission', Color=(1.0, 0.0, 0.0, 1.0), Strength=8.0)
    if case == 'rr_enabled':
        # Render the reloaded file to exercise the persisted opt-in.
        blend_path = str(directory / 'rr_enabled.blend')
        assert bpy.ops.wm.save_as_mainfile(filepath=blend_path) == {'FINISHED'}
        scene.eevee.use_dlss_ray_reconstruction = False
        assert bpy.ops.wm.open_mainfile(filepath=blend_path) == {'FINISHED'}
        scene = bpy.context.scene
        assert scene.eevee.use_dlss_ray_reconstruction is True, 'Ray Reconstruction did not survive reload'

    for frame in RR_FRAMES.get(case, [1]):
        scene.frame_set(frame)
        label = case if frame == 1 else f'{case}_{frame:04}'
        rgb = render_patch(scene, directory / f'{label}.exr')
        assert rgb[0] > 1.0 and max(abs(rgb[1]), abs(rgb[2])) < 0.1 * rgb[0], (
            f'{label}: expected red HDR emission, got {rgb}'
        )


def check_evidence(case, log_path):
    log = log_path.read_text(encoding='utf-8', errors='replace')
    evaluations = [tuple(map(int, match.groups())) for match in EVALUATION.finditer(log)]
    if case not in RR_FRAMES:
        if evaluations:
            raise RuntimeError(f'{case}: unexpected successful DLSS RR evaluations: {evaluations}')
        return
    if [evaluation[4] for evaluation in evaluations] != RR_FRAMES[case] or evaluations[0][5] != 1:
        raise RuntimeError(f'{case}: expected successful DLSS RR on frames {RR_FRAMES[case]} '
                           f'with an initial reset, got {evaluations}')
    for width, height, out_width, out_height, frame, _ in evaluations:
        if (out_width, out_height) != EXTENT or not (0 < width < out_width and 0 < height < out_height):
            raise RuntimeError(f'Bad DLSS RR extent on frame {frame}: {width}x{height} -> {out_width}x{out_height}')
    for match in EVALUATION.finditer(log):
        print(f'{case}: {match[0]}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True, help='Path to NGX-enabled Blender')
    parser.add_argument('--output-dir', type=Path, required=True, help='New directory for render artifacts and Blender logs')
    parser.add_argument('--timeout', type=float, default=300, help='Per-worker Blender timeout in seconds')
    args = parser.parse_args()
    blender = args.blender.resolve(strict=True)
    directory = args.output_dir.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    command = [
        str(blender), '--background', '--factory-startup', '--gpu-backend', 'vulkan',
        '--debug-gpu-backend-no-fallback', '--log', 'eevee', '--log-level', 'debug',
        '--python-exit-code', '1', '--python', str(Path(__file__).resolve()),
        '--', '--render-worker', str(directory),
    ]
    for case in CASES:
        log_path = directory / f'{case}.log'
        try:
            with log_path.open('wb') as log_file:
                subprocess.run([*command, case], stdout=log_file, stderr=subprocess.STDOUT,
                               timeout=args.timeout, check=True)
            check_evidence(case, log_path)
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            raise SystemExit(f'{error}\nBlender log: {log_path}') from error
    red = {}
    for case in ('rr_enabled', 'rr_default', 'dlss_disabled'):
        log = (directory / f'{case}.log').read_text(encoding='utf-8', errors='replace')
        match = re.search(rf'{case}: mean emitter RGB = \(([^,]+),', log)
        if match is None:
            raise RuntimeError(f'{case}: missing emitter RGB evidence')
        red[case] = float(match[1])
    reference = red['dlss_disabled']
    if any(not 0.8 * reference <= value <= 1.2 * reference for value in red.values()):
        raise RuntimeError(f'DLSS did not preserve HDR emission brightness: {red}')
    print(f'Passed: no DLSS RR evaluations when RR is left at its scene default or DLSS render is disabled.\n'
          f'Blender logs and render artifacts: {directory}')


if __name__ == '__main__':
    if sys.argv[-4:-2] == ['--', '--render-worker']:
        render_worker(Path(sys.argv[-2]), sys.argv[-1])
    else:
        main()
