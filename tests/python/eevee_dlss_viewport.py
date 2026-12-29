# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Vulkan/NGX GUI smoke test for the EEVEE rendered viewport.

On a supported NVIDIA GPU with an interactive desktop, run with system Python:
  python tests/python/eevee_dlss_viewport.py --blender /path/to/blender --output-dir /path/to/new-dir
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import traceback


INITIAL, MOVED, DISABLED, REENABLED = range(1, 5)
EVALUATION = re.compile(r'DLSS(?: RR)? viewport evaluated (\d+)x(\d+) -> (\d+)x(\d+) \(frame (\d+), reset ([01])\)')


def evaluations(log_path, ray_reconstruction):
    log = log_path.read_text(encoding='utf-8', errors='replace')
    marker = "DLSS RR viewport" if ray_reconstruction else "DLSS viewport"
    return [tuple(map(int, match.groups())) for match in EVALUATION.finditer(log)
            if match[0].startswith(marker)]


def viewport_worker(log_path, ray_reconstruction, dof):
    import bpy

    window = bpy.context.window
    scene = window.scene
    area = next(area for area in window.screen.areas if area.type == 'VIEW_3D')
    space = area.spaces.active
    stage = 0
    disabled_draws = 0

    def observe_draw():
        nonlocal disabled_draws
        if stage == DISABLED and bpy.context.area == area:
            disabled_draws += 1

    handler = bpy.types.SpaceView3D.draw_handler_add(observe_draw, (), 'WINDOW', 'POST_PIXEL')

    def advance():
        nonlocal stage
        if stage == 0:
            scene.render.engine = 'BLENDER_EEVEE'
            scene.eevee.taa_samples = 8
            scene.eevee.dlss_viewport_quality = 'QUALITY'
            scene.eevee.use_dlss_render = False
            scene.eevee.use_dlss_viewport = True
            if dof:
                space.overlay.show_overlays = False
                scene.camera.data.dof.use_dof = True
                scene.camera.data.dof.focus_distance = 1.0
                scene.camera.data.dof.aperture_fstop = 0.7
            if ray_reconstruction:
                scene.eevee.use_dlss_ray_reconstruction = True
            scene.frame_set(INITIAL)
            space.region_3d.view_perspective = 'CAMERA'
            space.shading.type = 'RENDERED'
            stage = INITIAL
        elif stage == DISABLED:
            if disabled_draws >= 2:
                print('DLSS disabled: observed viewport redraws', flush=True)
                scene.eevee.use_dlss_viewport = True
                scene.frame_set(REENABLED)
                stage = REENABLED
        elif any(sample[4] == stage for sample in evaluations(log_path, ray_reconstruction)):
            if stage == INITIAL:
                scene.camera.location.x += 0.25
                if dof:
                    scene.camera.data.dof.focus_object = bpy.data.objects['Cube']
                scene.frame_set(MOVED)
                stage = MOVED
            elif stage == MOVED:
                scene.eevee.use_dlss_viewport = False
                scene.frame_set(DISABLED)
                stage = DISABLED
            else:
                bpy.types.SpaceView3D.draw_handler_remove(handler, 'WINDOW')
                print('DLSS viewport worker finished', flush=True)
                with bpy.context.temp_override(window=window):
                    bpy.ops.wm.quit_blender()
                return None
        area.tag_redraw()
        return 0.2

    def tick():
        try:
            return advance()
        except Exception:
            traceback.print_exc()
            # Exceptions in application timers bypass --python-exit-code.
            sys.stderr.flush()
            sys.stdout.flush()
            os._exit(1)

    bpy.app.timers.register(tick, first_interval=0.1)


def check_evidence(log_path, worker_log_path, ray_reconstruction):
    worker_log = worker_log_path.read_text(encoding='utf-8', errors='replace')
    if ('DLSS disabled: observed viewport redraws' not in worker_log or
            'DLSS viewport worker finished' not in worker_log):
        raise RuntimeError('Viewport worker did not complete each test phase')

    first_resets = {}
    for width, height, out_width, out_height, frame, reset in evaluations(log_path, ray_reconstruction):
        if not (0 < width < out_width and 0 < height < out_height):
            raise RuntimeError(f'Invalid DLSS extent on frame {frame}: {width}x{height} -> {out_width}x{out_height}')
        first_resets.setdefault(frame, reset)

    expected = [(INITIAL, 1), (MOVED, 0), (REENABLED, 1)]
    if list(first_resets.items()) != expected:
        raise RuntimeError(f'Expected first DLSS viewport evaluations (frame, reset) {expected}; got {first_resets}')
    print(f'Passed: DLSS viewport evaluations (frame, reset) {expected}; no evaluations while disabled.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True, help='Path to NGX-enabled Blender')
    parser.add_argument('--output-dir', type=Path, required=True, help='New directory for Blender logs')
    parser.add_argument('--timeout', type=float, default=180, help='Blender timeout in seconds')
    parser.add_argument('--ray-reconstruction', action='store_true')
    parser.add_argument('--dof', action='store_true')
    args = parser.parse_args()
    blender = args.blender.resolve(strict=True)
    directory = args.output_dir.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    log_path = directory / 'eevee.log'
    worker_log_path = directory / 'blender.log'
    command = [
        str(blender), '--factory-startup', '--no-splash', '--window-geometry', '30', '30', '1200', '800',
        '--gpu-backend', 'vulkan', '--debug-gpu-backend-no-fallback',
        '--log', 'eevee', '--log-level', 'debug', '--log-file', str(log_path),
        '--python-exit-code', '1', '--python', str(Path(__file__).resolve()),
        '--', '--viewport-worker', str(log_path), str(int(args.ray_reconstruction)), str(int(args.dof)),
    ]
    try:
        with worker_log_path.open('wb') as worker_log:
            subprocess.run(command, stdout=worker_log, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
        check_evidence(log_path, worker_log_path, args.ray_reconstruction)
    except subprocess.TimeoutExpired as error:
        raise SystemExit(
            f'Viewport worker timed out after {args.timeout:g}s waiting for DLSS or a viewport redraw.\n'
            f'Blender logs: {directory}'
        ) from error
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(f'{error}\nBlender logs: {directory}') from error
    print(f'Blender logs: {directory}')


if __name__ == '__main__':
    if sys.argv[-4:-3] == ['--viewport-worker']:
        viewport_worker(Path(sys.argv[-3]), sys.argv[-2] == '1', sys.argv[-1] == '1')
    else:
        main()
