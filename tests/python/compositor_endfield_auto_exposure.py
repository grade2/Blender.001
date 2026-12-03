# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Render an appended auto-exposure group in a scene compositor effect."""

import argparse
from pathlib import Path
import sys
import tempfile

import bpy
import numpy as np


def append_asset(path, name):
    with bpy.data.libraries.load(str(path), link=False, assets_only=True) as (source, destination):
        assert name in source.node_groups, (name, source.node_groups)
        destination.node_groups = [name]
    group, = destination.node_groups
    assert group is not None and group.bl_idname == 'CompositorNodeTree', name
    return group


def render_sequence(group, directory, device, frames, controls=None):
    scene = bpy.context.scene
    scene.render.engine = 'CYCLES'
    scene.cycles.samples = 1
    scene.cycles.use_denoising = False
    scene.render.compositor_device = device
    height, width, _ = frames[0].shape
    scene.render.resolution_x = width
    scene.render.resolution_y = height
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'
    scene.render.filepath = str(directory / 'frame_')
    scene.view_settings.view_transform = 'Standard'
    scene.frame_start, scene.frame_end, scene.frame_step = 1, len(frames), 1

    tree = bpy.data.node_groups.new('Auto Exposure Test Host', 'CompositorNodeTree')
    scene.compositor_effects.clear()
    # Frame Buffer only has history when evaluated as a scene compositor effect.
    scene.compositor_effects.new('Auto Exposure Test').node_group = tree
    tree.interface.new_socket(name='Image', in_out='OUTPUT', socket_type='NodeSocketColor')
    output = tree.nodes.new('NodeGroupOutput')
    effect = tree.nodes.new('CompositorNodeGroup')
    effect.node_tree = group
    tree.links.new(effect.outputs['Image'], output.inputs['Image'])
    for name, value in (controls or {}).items():
        if isinstance(value, str):
            effect.inputs[name].driver_add('default_value').driver.expression = value
        else:
            effect.inputs[name].default_value = value

    source = None
    for frame, pixels in enumerate(frames, start=1):
        image = bpy.data.images.new(f'Exposure Input {frame}', width, height, alpha=True, float_buffer=True)
        image.colorspace_settings.name = 'Non-Color'
        image.alpha_mode = 'PREMUL'
        image.pixels.foreach_set(np.asarray(pixels, dtype=np.float32).ravel())
        image.update()
        node = tree.nodes.new('CompositorNodeImage')
        node.image = image
        if source is None:
            source = node.outputs['Image']
        else:
            mix = tree.nodes.new('ShaderNodeMix')
            mix.data_type = 'RGBA'
            mix.clamp_result = False
            mix.inputs[0].driver_add('default_value').driver.expression = f'frame >= {frame}'
            tree.links.new(source, mix.inputs[6])
            tree.links.new(node.outputs['Image'], mix.inputs[7])
            source = mix.outputs[2]
    tree.links.new(source, effect.inputs['Image'])
    assert not [link for link in tree.links if not link.is_valid]
    assert bpy.ops.render.render(animation=True) == {'FINISHED'}

    result = []
    for frame in range(1, len(frames) + 1):
        image = bpy.data.images.load(str(directory / f'frame_{frame:04}.exr'))
        try:
            assert tuple(image.size) == (width, height), (frame, tuple(image.size))
            pixels = np.empty((height, width, 4), dtype=np.float32)
            image.pixels.foreach_get(pixels.ravel())
            assert np.isfinite(pixels).all(), (frame, 'Non-finite render output')
            result.append(pixels)
        finally:
            bpy.data.images.remove(image)
    return np.stack(result)


DEFAULTS = {
    'Histogram Min EV': -8.0,
    'Histogram Max EV': 4.0,
    'Meter Min EV': -8.0,
    'Meter Max EV': 4.0,
    'Low Percentile': 0.1,
    'High Percentile': 0.9,
    'Compensation': 0.0,
    'Min Exposure EV': -8.0,
    'Max Exposure EV': 8.0,
    'Speed Up': 3.0,
    'Speed Down': 1.0,
    'Delta Time': 1.0 / 24.0,
    'Delay Frames': 4,
    'Reset History': False,
}


def target_exposure(image, controls):
    luminance = image[..., :3] @ np.array((0.2126, 0.7152, 0.0722))
    lo, hi = controls['Histogram Min EV'], controls['Histogram Max EV']
    step = (hi - lo) / 16
    ev = np.log2(np.maximum(luminance, 1e-12))
    buckets = np.clip(np.floor((ev - lo) / step), 0, 15).astype(np.intp)
    histogram = np.bincount(buckets.ravel(), minlength=16) / luminance.size
    ends = np.cumsum(histogram)
    starts = np.r_[0.0, ends[:-1]]
    overlap = np.maximum(0, np.minimum(ends, controls['High Percentile']) -
                         np.maximum(starts, controls['Low Percentile']))
    representatives = np.clip(lo + step * np.arange(16), controls['Meter Min EV'], controls['Meter Max EV'])
    # Rejected percentile mass contributes zero but remains in the denominator.
    metered_ev = np.dot(overlap, representatives) / histogram.sum()
    metered_luminance = np.clip(2 ** metered_ev, 0.01, 8.0)
    return np.clip(0.18 * 2 ** controls['Compensation'] / metered_luminance,
                   2 ** controls['Min Exposure EV'], 2 ** controls['Max Exposure EV'])


def reference_sequence(frames, controls, reset_frames):
    expected = np.array(frames, dtype=np.float64)
    targets = []
    delay = controls['Delay Frames']
    applied = 1.0
    for frame, (source, output) in enumerate(zip(frames, expected), start=1):
        if frame in reset_frames:
            targets.clear()
            applied = 1.0
        if len(targets) >= delay:
            previous_target = targets[-delay]
            speed = controls['Speed Up'] if previous_target > applied else controls['Speed Down']
            applied += (previous_target - applied) * np.clip(controls['Delta Time'] * speed, 0.0, 1.0)
        output[..., :3] *= applied
        targets.append(target_exposure(source, controls))
    return expected


def banded_image(*bands):
    # Bands specify RGB, alpha, and row count in the bottom-up Blender pixel buffer.
    image = np.concatenate([
        np.broadcast_to(np.array((*rgb, alpha), dtype=np.float32), (rows, 16, 4))
        for rgb, alpha, rows in bands
    ])
    assert image.shape == (16, 16, 4), image.shape
    return image


def solid(luminance, alpha=1.0):
    return banded_image(((luminance,) * 3, alpha, 16))


def main(asset, device):
    group = append_asset(asset, 'Endfield Delayed Auto Exposure')
    dark, bright, probe = solid(2 ** -9.25), solid(2 ** 3.75), solid(0.5, 0.625)
    bands = banded_image(
        ((1 / 64,) * 3, 0.5, 3),
        ((0.5, 0.25, 0.125), 0.75, 9),
        ((6.0, 3.0, 1.0), 0.875, 4),
    )
    cases = (
        ('history_and_reset', [dark, bright, probe, dark, dark, probe], {'Delay Frames': 1}, (5,)),
        ('percentiles_and_meter_limits', [bands, probe], {
            'Delay Frames': 1,
            'Low Percentile': 0.15,
            'High Percentile': 0.8,
            'Meter Min EV': -3.0,
            'Meter Max EV': 0.0,
            'Compensation': 0.75,
            'Delta Time': 1.0,
        }, ()),
        ('exposure_limits', [dark, bright, probe], {
            'Delay Frames': 1,
            'Compensation': 0.5,
            'Min Exposure EV': -2.0,
            'Max Exposure EV': 1.0,
            'Delta Time': 1.0,
        }, ()),
        ('default_delay_and_queue_reset',
         [dark, bright, probe, probe, probe, bright, probe, probe, probe, probe, probe],
         {}, (6,)),
    )
    with tempfile.TemporaryDirectory() as temporary:
        for name, frames, overrides, reset in cases:
            directory = Path(temporary) / name
            directory.mkdir()
            expected = reference_sequence(frames, DEFAULTS | overrides, reset)
            inputs = overrides.copy()
            if reset:
                inputs['Reset History'] = ' or '.join(f'frame == {frame}' for frame in reset)
            actual = render_sequence(group, directory, device, frames, inputs)
            for frame, (rendered, reference) in enumerate(zip(actual, expected), start=1):
                np.testing.assert_allclose(rendered, reference, atol=2e-4, rtol=2e-4,
                                           err_msg=f'{device}: {name}, frame {frame}')
            print(f'{device}: {name}: max abs error {np.max(np.abs(actual - expected)):.6g}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('asset', type=Path, help='Blend file containing the appended auto-exposure asset')
    parser.add_argument('--device', choices=('CPU', 'GPU'), default='CPU')
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    main(args.asset.resolve(), args.device)
