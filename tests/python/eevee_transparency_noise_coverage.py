# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Numerical one-sample EEVEE transparency coverage (without DLSS).

Run in background Blender with --factory-startup --python-exit-code 1 --python <script>.
Pass -- --write-blend <path> to save an editable DLSS Quality comparison scene instead.
"""

import argparse
from pathlib import Path
import sys
import tempfile

import bpy
import numpy as np


MODES = ('HASH', 'BLUE_NOISE', 'STBN')
FRAMES = (1, 2, 7)
SPACINGS = (0.001, 0.05, 0.5)
EXTENT = (960, 384)
COVERAGE_TOLERANCE = 0.025
MASK_DIFFERENCE_MIN = 0.05


def configure_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.name = 'Dithered transparency coverage'
    scene.render.engine = 'BLENDER_EEVEE'
    scene.render.resolution_x, scene.render.resolution_y = EXTENT
    scene.render.resolution_percentage = 100
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    scene.render.film_transparent = False
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_depth = '32'
    scene.eevee.taa_render_samples = 1
    scene.eevee.taa_samples = 1
    scene.eevee.use_dlss_render = False
    scene.eevee.use_dlss_viewport = False
    scene.eevee.use_raytracing = False
    scene.frame_end = FRAMES[-1]
    scene['override_pixel_jitter_sample'] = [0.0, 0.0]

    world = bpy.data.worlds.new('Black background')
    world.use_nodes = True
    world.node_tree.nodes.get('Background').inputs['Strength'].default_value = 0.0
    scene.world = world
    scene.view_settings.view_transform = 'Standard'

    camera = bpy.data.cameras.new('Coverage camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = 9.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)
    scene.camera.location.z = 5.0

    material = bpy.data.materials.new('White emissive / 50% transparent')
    material.surface_render_method = 'DITHERED'
    material.use_nodes = True
    nodes = material.node_tree.nodes
    links = material.node_tree.links
    nodes.clear()
    emission = nodes.new('ShaderNodeEmission')
    emission.location = (-220, 80)
    transparent = nodes.new('ShaderNodeBsdfTransparent')
    transparent.location = (-220, -80)
    mix = nodes.new('ShaderNodeMixShader')
    mix.location = (0, 80)
    mix.inputs[0].default_value = 0.5
    output = nodes.new('ShaderNodeOutputMaterial')
    output.location = (220, 80)
    links.new(emission.outputs[0], mix.inputs[1])
    links.new(transparent.outputs[0], mix.inputs[2])
    links.new(mix.outputs[0], output.inputs['Surface'])

    # Keep both cards in one object and material. The shape key moves only the rear card.
    rear = []
    corners = [(-1.2, -1.35), (1.2, -1.35), (1.2, 1.35), (-1.2, 1.35)]
    for index, spacing in enumerate(SPACINGS):
        mesh = bpy.data.meshes.new(f'Stacked cards / gap {spacing:g}')
        mesh.from_pydata([(x, y, z) for z in (0.0, -spacing) for x, y in corners],
                         [], [(0, 1, 2, 3), (4, 5, 6, 7)])
        mesh.materials.append(material)
        panel = bpy.data.objects.new(mesh.name, mesh)
        scene.collection.objects.link(panel)
        panel.location.x = (index - 1) * 3.0
        panel.shape_key_add(name='Basis')
        key = panel.shape_key_add(name='Move rear card out of view')
        for point in list(key.data)[4:]:
            point.co.x += 20.0
        rear.append(key)
    return scene, rear


def write_manual_scene(scene, filepath, mode, legacy):
    if not legacy:
        scene.eevee.transparency_dither_noise = mode
        scene.eevee.use_dlss_render = True
        scene.eevee.dlss_render_quality = 'QUALITY'
        scene.eevee.use_dlss_viewport = True
        scene.eevee.dlss_viewport_quality = 'QUALITY'
        # Allow DLSS to use its normal camera jitter.
        del scene['override_pixel_jitter_sample']
        camera = scene.camera
        camera.keyframe_insert(data_path='location', index=0, frame=FRAMES[0])
        camera.location.x += 0.24
        camera.keyframe_insert(data_path='location', index=0, frame=FRAMES[-1])
        scene.frame_set(FRAMES[0])
    scene.render.image_settings.file_format = 'PNG'
    for screen in bpy.data.screens:
        for area in screen.areas:
            if area.type == 'VIEW_3D':
                area.spaces.active.region_3d.view_perspective = 'CAMERA'
    bpy.ops.wm.save_as_mainfile(filepath=str(filepath.resolve()))


def render_masks(scene, rear, filepath, frame, stacked):
    scene.frame_set(frame)
    for key in rear:
        key.value = float(not stacked)
    scene.render.filepath = str(filepath)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}, 'EEVEE still render failed'
    image = bpy.data.images.load(str(filepath), check_existing=False)
    try:
        width, height = EXTENT
        assert tuple(image.size) == EXTENT and image.channels == 4, 'Unexpected EXR dimensions or channels'
        pixels = np.empty(width * height * 4, dtype=np.float32)
        image.pixels.foreach_get(pixels)
        rgb = pixels.reshape(height, width, 4)[:, :, :3]
        # Measure interiors only. No geometry edges, display transform, or reconstruction enter the mask.
        # Use fixed identical pixel ROIs in the paired renders, each covering 192 x 224 pixels.
        masks = []
        for index in range(len(SPACINGS)):
            x = (2 * index + 1) * width // 6
            y = height // 2
            roi = rgb[y - 112:y + 112, x - 96:x + 96, :]
            mask = roi[:, :, 0] > 0.5
            assert np.all(np.abs(roi - mask[:, :, None]) < 0.01), (
                'The one-sample exposure was not binary black/white; check the scene and render settings'
            )
            masks.append(mask)
        return masks
    finally:
        bpy.data.images.remove(image)


def check_masks(scene, rear, filepath, legacy):
    modes = ('HASH',) if legacy else MODES
    reference_masks = {}
    for mode in modes:
        if not legacy:
            scene.eevee.transparency_dither_noise = mode
        for frame in FRAMES:
            front = render_masks(scene, rear, filepath, frame, stacked=False)
            stacked = render_masks(scene, rear, filepath, frame, stacked=True)
            if frame == FRAMES[0]:
                reference_masks[mode] = stacked
            for spacing, f, s in zip(SPACINGS, front, stacked):
                label = f'{mode} frame {frame} gap {spacing:g}'
                front_coverage, stacked_coverage = f.mean(), s.mean()
                print(f'{label}: front={front_coverage:.4f}, stacked={stacked_coverage:.4f}', flush=True)
                assert not np.any(f & ~s), f'{label}: adding a rear layer removed front coverage'
                assert abs(front_coverage - 0.5) <= COVERAGE_TOLERANCE, f'{label}: expected front coverage of 0.50'
                # Legacy world-position hashing can correlate closely spaced layers. Do not require
                # independent stacked coverage from it, but still check its single-layer control.
                if mode != 'HASH':
                    assert abs(stacked_coverage - 0.75) <= COVERAGE_TOLERANCE, (
                        f'{label}: expected independent two-layer coverage of 0.75'
                    )
                if mode == 'STBN' and frame == FRAMES[1]:
                    index = SPACINGS.index(spacing)
                    change = np.mean(s != reference_masks[mode][index])
                    assert change >= MASK_DIFFERENCE_MIN, f'{label}: one-sample STBN phase did not advance'
        repeated = render_masks(scene, rear, filepath, FRAMES[0], stacked=True)
        assert all(np.array_equal(a, b) for a, b in zip(reference_masks[mode], repeated)), (
            f'{mode}: repeated render at frame {FRAMES[0]} changed the coverage mask'
        )
    if not legacy:
        for index, mode in enumerate(MODES):
            for other_mode in MODES[:index]:
                for spacing, a, b in zip(SPACINGS, reference_masks[mode], reference_masks[other_mode]):
                    assert np.mean(a != b) >= MASK_DIFFERENCE_MIN, (
                        f'{mode} and {other_mode} selected nearly identical masks at gap {spacing:g}'
                    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--write-blend', type=Path, help='Save an editable comparison scene instead of rendering')
    parser.add_argument('--mode', choices=MODES, default='STBN', help='Noise mode for the saved comparison scene')
    parser.add_argument('--legacy-hash-only', action='store_true', help='Profile the fixture on an older Blender build')
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    scene, rear = configure_scene()
    if not args.legacy_hash_only:
        assert 'transparency_dither_noise' in scene.eevee.bl_rna.properties, (
            'This Blender build does not expose EEVEE transparency_dither_noise'
        )
    if args.write_blend:
        write_manual_scene(scene, args.write_blend, args.mode, args.legacy_hash_only)
        return
    with tempfile.TemporaryDirectory() as directory:
        check_masks(scene, rear, Path(directory) / 'coverage.exr', args.legacy_hash_only)
    print('EEVEE single-sample dither coverage passed')


if __name__ == '__main__':
    main()
