# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Vulkan/NGX hardware smoke test for EEVEE final-render DLSS history.

Run with system Python against an NGX-enabled Blender on a supported NVIDIA GPU:
  python tests/python/eevee_dlss_final_render.py --blender /path/to/blender --output-dir /path/to/new-dir
"""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys


EXTENT = (640, 360)
ANIMATION_FRAMES = (1, 2, 4, 5)
STILL_FRAME = 6
SKIPPED_FILE = 'frame_0003.png'
SKIP_SENTINEL = b'Pre-existing frame 3: Blender should not overwrite this file.\n'
EVALUATION = re.compile(r'DLSS render evaluated (\d+)x(\d+) -> (\d+)x(\d+) \(frame (\d+), reset ([01])\)')


def render_scene(directory):
    import bpy

    # Factory startup supplies a camera, a cube and a light.
    scene = bpy.context.scene
    render = scene.render
    render.engine = 'BLENDER_EEVEE'
    render.resolution_x, render.resolution_y = EXTENT
    render.resolution_percentage = 100
    render.use_compositing = False
    render.use_sequencer = False
    render.use_file_extension = True
    render.use_overwrite = False
    render.save_output = True
    render.image_settings.file_format = 'PNG'
    render.filepath = str(directory / 'frame_')
    scene.eevee.use_dlss_render = True
    scene.eevee.dlss_render_quality = 'QUALITY'
    scene.eevee.taa_render_samples = 4

    scene.frame_start, scene.frame_end, scene.frame_step = 1, 5, 1
    cube = bpy.data.objects['Cube']
    cube.location.x = -0.8
    cube.keyframe_insert(data_path='location', index=0, frame=1)
    cube.location.x = 0.8
    cube.keyframe_insert(data_path='location', index=0, frame=STILL_FRAME)

    (directory / SKIPPED_FILE).write_bytes(SKIP_SENTINEL)
    if bpy.ops.render.render(animation=True) != {'FINISHED'}:
        raise RuntimeError('EEVEE animation render did not finish')

    # This is a separate job for the same scene/layer/view, immediately following frame 5.
    scene.frame_set(STILL_FRAME)
    render.filepath = str(directory / 'new_job.png')
    if bpy.ops.render.render(write_still=True) != {'FINISHED'}:
        raise RuntimeError('EEVEE still render did not finish')


def check_evidence(directory, log):
    evaluations = [tuple(map(int, match.groups())) for match in EVALUATION.finditer(log)]
    observed = [(frame, reset) for _, _, _, _, frame, reset in evaluations]
    expected = [(1, 1), (2, 0), (4, 1), (5, 0), (STILL_FRAME, 1)]
    if observed != expected:
        raise RuntimeError(
            f'Expected successful DLSS evaluations (frame, reset) {expected}, got {observed}. '
            'An empty list can indicate unavailable NGX or an EEVEE fallback.'
        )
    for width, height, out_width, out_height, frame, _ in evaluations:
        if (out_width, out_height) != EXTENT or not (0 < width < out_width and 0 < height < out_height):
            raise RuntimeError(f'Bad DLSS extent on frame {frame}: {width}x{height} -> {out_width}x{out_height}')

    if (directory / SKIPPED_FILE).read_bytes() != SKIP_SENTINEL:
        raise RuntimeError('The pre-existing frame was overwritten instead of skipped')
    outputs = [directory / f'frame_{frame:04d}.png' for frame in ANIMATION_FRAMES]
    outputs.append(directory / 'new_job.png')
    for output in outputs:
        data = output.read_bytes()
        if not (data.startswith(b'\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR') and data[-8:-4] == b'IEND'):
            raise RuntimeError(f'{output.name} is not a complete PNG')
        if struct.unpack_from('>II', data, 16) != EXTENT:
            raise RuntimeError(f'{output.name} does not have expected size {EXTENT}')
    print(f'Passed: DLSS evaluations {observed} and {len(outputs)} PNGs at {EXTENT[0]}x{EXTENT[1]}.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--blender', type=Path, required=True, help='Path to NGX-enabled Blender')
    parser.add_argument('--output-dir', type=Path, required=True, help='New directory for PNGs and Blender log')
    parser.add_argument('--timeout', type=float, default=300, help='Blender timeout in seconds')
    args = parser.parse_args()
    blender = args.blender.resolve(strict=True)
    directory = args.output_dir.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    log_path = directory / 'blender.log'
    command = [
        str(blender), '--background', '--factory-startup', '--gpu-backend', 'vulkan',
        '--debug-gpu-backend-no-fallback', '--log', 'eevee', '--log-level', 'debug',
        '--python-exit-code', '1', '--python', str(Path(__file__).resolve()),
        '--', '--render-worker', str(directory),
    ]
    try:
        with log_path.open('wb') as log_file:
            subprocess.run(command, stdout=log_file, stderr=subprocess.STDOUT, timeout=args.timeout, check=True)
        check_evidence(directory, log_path.read_text(encoding='utf-8', errors='replace'))
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        raise SystemExit(f'{error}\nBlender log: {log_path}') from error
    print(f'Blender log and PNGs: {directory}')


if __name__ == '__main__':
    if sys.argv[-2:-1] == ['--render-worker']:
        render_scene(Path(sys.argv[-1]))
    else:
        main()
