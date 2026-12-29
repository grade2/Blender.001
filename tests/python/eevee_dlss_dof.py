# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Hardware regression: camera focus and DLSS must both affect the final image.

python tests/python/eevee_dlss_dof.py --blender /path/to/blender --output-dir /new/directory
"""

import argparse
from pathlib import Path
import re
import subprocess
import sys


def render(directory, mode):
    import bpy
    import numpy as np

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x = 640
    scene.render.resolution_y = 360
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.use_compositing = False
    scene.view_layers[0].use_pass_z = False
    scene.eevee.taa_render_samples = 4
    scene.eevee.use_dlss_render = mode != 'native'
    scene.eevee.use_dlss_ray_reconstruction = mode == 'rr'
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    bpy.ops.object.camera_add()
    scene.camera = bpy.context.object
    camera = scene.camera.data
    camera.lens = 50
    camera.dof.use_dof = True
    camera.dof.aperture_fstop = 0.85
    camera.dof.aperture_blades = 6

    # Both cards project to 240 x 200 pixels. Alternate black and white 10 px strips.
    mat = bpy.data.materials.new('White')
    tree = mat.node_tree
    emission = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(emission.outputs[0], tree.nodes.get('Material Output').inputs[0])
    for x, distance in ((-160, 1), (160, 4)):
        scale = distance * camera.sensor_width / (camera.lens * 640)
        for i in range(24):
            bpy.ops.mesh.primitive_plane_add(size=1, location=((x - 115 + i * 10) * scale, 0, -distance))
            plane = bpy.context.object
            plane.scale = (10 * scale, 200 * scale, 1)
            if i % 2:
                plane.data.materials.append(mat)

    for frame, distance in enumerate((1, 4), 1):
        scene.frame_set(frame)
        camera.dof.focus_distance = distance
        path = directory / f'{mode}_{frame}.exr'
        scene.render.filepath = str(path)
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        rgba = np.empty(640 * 360 * 4, dtype=np.float32)
        image.pixels.foreach_get(rgba)
        bpy.data.images.remove(image)
        rgba = rgba.reshape(360, 640, 4)
        assert np.isfinite(rgba).all()
        assert rgba[:20, :, 3].max() < 0.01
        contrast = []
        edges = []
        for x in (160, 480):
            patch = rgba[130:230, x - 70:x + 70]
            assert patch[..., 3].min() > 0.98
            contrast.append(float(patch[..., 0].std()))
            alpha = rgba[40:120, x - 70:x + 70, 3]
            edges.append(int(np.count_nonzero((alpha > 0.1) & (alpha < 0.9))))
        sharp, blurred = frame - 1, 2 - frame
        print(mode, distance, 'contrast', contrast, 'soft edge pixels', edges, flush=True)
        assert contrast[sharp] > 0.25 and contrast[sharp] > 2 * contrast[blurred]
        assert edges[blurred] > edges[sharp] + 600


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True)
    parser.add_argument('--output-dir', type=Path, required=True)
    args = parser.parse_args()
    directory = args.output_dir.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    for mode in ('native', 'sr', 'rr'):
        command = [
            str(args.blender.resolve()), '-b', '--factory-startup', '--gpu-backend', 'vulkan',
            '--debug-gpu-backend-no-fallback', '--log', 'eevee', '--log-level', 'debug',
            '--python-exit-code', '1', '-P', str(Path(__file__).resolve()), '--', str(directory), mode,
        ]
        log = directory / f'{mode}.log'
        with log.open('wb') as output:
            subprocess.run(command, stdout=output, stderr=subprocess.STDOUT, check=True, timeout=180)
        evaluations = re.findall(r'DLSS( RR)? render evaluated (\d+)x(\d+) -> 640x360 \(frame (\d+),',
                                 log.read_text(encoding='utf-8', errors='replace'))
        expected = [] if mode == 'native' else [(mode == 'rr', 1), (mode == 'rr', 2)]
        assert [(bool(rr), int(frame)) for rr, w, h, frame in evaluations] == expected, (log, evaluations)
        assert all(0 < int(w) < 640 and 0 < int(h) < 360 for rr, w, h, frame in evaluations)
        print(mode, 'passed', evaluations)


if __name__ == '__main__':
    if '--' in sys.argv:
        render(Path(sys.argv[-2]), sys.argv[-1])
    else:
        main()
