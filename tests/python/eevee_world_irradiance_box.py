# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Measure probe-grid artifacts on the floor of a five-sided Diffuse BSDF box.

Run from the Blender checkout with a Vulkan ray-query-capable Blender:
  python tests/python/eevee_world_irradiance_box.py --blender /path/to/blender
Use --output-dir to retain the fixture and paired DDGI-on/off EXRs.
Use --max-grid-rms to enforce a limit on the relative grid-phase RMS.
"""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


SIZE = 192
VIEW_WIDTH = 3.0
PROBE_SPACING = 0.5
PERIOD = round(PROBE_SPACING * SIZE / VIEW_WIDTH)


def make_scene():
    import bpy
    from mathutils import Vector

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    render = scene.render
    render.engine = 'BLENDER_EEVEE'
    render.resolution_x = render.resolution_y = SIZE
    render.resolution_percentage = 100
    render.image_settings.file_format = 'OPEN_EXR'
    render.image_settings.color_mode = 'RGBA'
    render.image_settings.color_depth = '32'
    scene.eevee.taa_render_samples = 64
    scene.eevee.use_raytracing = False
    scene.world = bpy.data.worlds.new('Black world')
    scene.world.node_tree.nodes['Background'].inputs['Strength'].default_value = 0.0

    # Inward-facing floor and walls, with the top face removed. The floor lies
    # between probe slices and the camera samples only its flat central region.
    floor, top = 0.16, 2.66
    ring = ((-2, -2), (2, -2), (2, 2), (-2, 2))
    mesh = bpy.data.meshes.new('Open box')
    mesh.from_pydata([(x, y, z) for z in (floor, top) for x, y in ring], [],
                     [(0, 1, 2, 3), (0, 4, 5, 1), (1, 5, 6, 2), (2, 6, 7, 3), (3, 7, 4, 0)])
    mesh.update()
    box = bpy.data.objects.new(mesh.name, mesh)
    scene.collection.objects.link(box)
    material = bpy.data.materials.new('White diffuse')
    tree = material.node_tree
    tree.nodes.clear()
    diffuse = tree.nodes.new('ShaderNodeBsdfDiffuse')
    diffuse.inputs['Color'].default_value = (0.8, 0.8, 0.8, 1.0)
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(diffuse.outputs['BSDF'], output.inputs['Surface'])
    mesh.materials.append(material)

    # A grazing Sun lights one wall through the opening. The opposite wall
    # puts the entire floor in shadow, isolating the wall's diffuse bounce.
    sun_data = bpy.data.lights.new('Grazing Sun', 'SUN')
    sun_data.energy = 5.0
    sun_data.angle = 0.0
    sun = bpy.data.objects.new(sun_data.name, sun_data)
    scene.collection.objects.link(sun)
    sun.rotation_euler = Vector((1, 0, -0.45)).to_track_quat('-Z', 'Y').to_euler()

    camera_data = bpy.data.cameras.new('Floor camera')
    camera_data.type = 'ORTHO'
    camera_data.ortho_scale = VIEW_WIDTH
    scene.camera = bpy.data.objects.new(camera_data.name, camera_data)
    scene.collection.objects.link(scene.camera)
    scene.camera.location.z = top + 1.0
    return scene


def render_floor(scene, path):
    import bpy
    import numpy as np

    scene.render.filepath = str(path)
    result = bpy.ops.render.render(write_still=True)
    assert result == {'FINISHED'}, f'{path.name}: render failed: {result}'
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        rgba = np.empty(SIZE * SIZE * 4, dtype=np.float32)
        image.pixels.foreach_get(rgba)
    finally:
        bpy.data.images.remove(image)
    rgba = rgba.reshape(SIZE, SIZE, 4)
    assert np.all(np.isfinite(rgba)) and np.min(rgba[..., 3]) > 0.99, path.name
    return rgba[..., :3].mean(axis=2)


def measure_grid(floor):
    import numpy as np

    # Remove the local smooth lighting gradient via one-period box filtering.
    # Fold the residual over the probe grid, averaging out non-periodic error.
    border = PERIOD // 2
    width = SIZE - PERIOD
    tiles = width // PERIOD
    assert width % PERIOD == 0
    kernel = np.full(PERIOD + 1, 1.0 / PERIOD)
    kernel[[0, -1]] *= 0.5
    smooth = np.apply_along_axis(np.convolve, 0, floor, kernel, mode='valid')
    smooth = np.apply_along_axis(np.convolve, 1, smooth, kernel, mode='valid')
    crop = floor[border:-border, border:-border]
    mean = float(crop.mean())
    residual = (crop - smooth) / mean
    folded = residual.reshape(tiles, PERIOD, tiles, PERIOD).mean(axis=(0, 2))
    return mean, float(np.sqrt(np.mean(folded**2))), float(np.ptp(folded))


def worker(directory, keep_files, max_grid_rms):
    import bpy
    import numpy as np

    scene = make_scene()
    off = render_floor(scene, directory / 'ddgi_off.exr')
    scene.eevee.use_world_diffuse = True
    on_path = directory / 'ddgi_on.exr'
    if keep_files:
        scene.render.filepath = str(on_path)
        bpy.context.preferences.filepaths.save_version = 0
        bpy.ops.wm.save_as_mainfile(filepath=str(directory / 'ddgi_box.blend'))
    on = render_floor(scene, on_path)
    off_max = float(np.max(np.abs(off)))
    assert off_max < 1e-4, f'Unlit control floor is too bright: {off_max:.6f}'
    assert float((on - off).mean()) > 1e-3, 'World Diffuse did not light the floor'
    mean, grid_rms, grid_range = measure_grid(on - off)
    print(f'DDGI on mean={mean:.6f}, DDGI off max={off_max:.6f}, '
          f'grid RMS={grid_rms:.3%}, grid contrast (peak-to-peak)={grid_range:.3%}', flush=True)
    if max_grid_rms is not None:
        assert grid_rms <= max_grid_rms, f'Grid RMS {grid_rms:.3%} exceeds {max_grid_rms:.3%}'


def main():
    if '--' in sys.argv and sys.argv[sys.argv.index('--') + 1] == '--worker':
        _, directory, keep, threshold = sys.argv[sys.argv.index('--') + 1:]
        worker(Path(directory), keep == 'keep', float(threshold) if threshold != 'none' else None)
        return

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, help='Keep the .blend fixture and both EXRs in this directory')
    parser.add_argument('--max-grid-rms', type=float, help='Maximum grid RMS as a fraction (e.g. 0.03 for 3%%)')
    args = parser.parse_args()
    if args.max_grid_rms is not None and not 0.0 < args.max_grid_rms < 1.0:
        parser.error('--max-grid-rms must be between 0 and 1')
    threshold = str(args.max_grid_rms) if args.max_grid_rms is not None else 'none'
    command = [
        str(args.blender.resolve(strict=True)), '--background', '--factory-startup',
        '--gpu-backend', 'vulkan', '--debug-gpu-backend-no-fallback',
        '--python-exit-code', '1', '--python', str(Path(__file__).resolve()), '--', '--worker',
    ]
    env = os.environ.copy()
    env.pop('BLENDER_EEVEE_WORLD_IRRADIANCE', None)
    env['PYTHONDONTWRITEBYTECODE'] = '1'

    def run(directory, keep):
        subprocess.run([*command, str(directory), keep, threshold], env=env, check=True, timeout=300)

    if args.output_dir:
        args.output_dir.mkdir(parents=True, exist_ok=True)
        run(args.output_dir.resolve(), 'keep')
    else:
        with tempfile.TemporaryDirectory() as directory:
            run(directory, 'clean')


if __name__ == '__main__':
    main()
