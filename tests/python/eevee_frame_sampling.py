# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check that final EEVEE renders vary by frame but repeat at the same frame."""

from pathlib import Path
import tempfile

import bpy
from mathutils import Vector


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 1
    scene.render.resolution_x = scene.render.resolution_y = 64
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    # Keep camera sampling fixed so differences cannot come from pixel jitter.
    scene['override_pixel_jitter_sample'] = [0.0, 0.0]

    bpy.ops.mesh.primitive_plane_add(size=20)
    bpy.ops.mesh.primitive_cube_add(size=1, location=(0, 0, 0.8))
    bpy.ops.object.camera_add(location=(0, 0, 6))
    scene.camera = bpy.context.object
    scene.camera.data.type = 'ORTHO'
    scene.camera.data.ortho_scale = 5
    bpy.ops.object.light_add(type='SUN')
    sun = bpy.context.object
    sun.rotation_euler = Vector((0.35, 0.25, -1)).to_track_quat('-Z', 'Y').to_euler()
    sun.data.energy = 3
    sun.data.angle = 0.5
    sun.data.use_shadow_jitter = True

    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'sample.exr'

        def render(frame):
            scene.frame_set(frame)
            scene.render.filepath = str(path)
            bpy.ops.render.render(write_still=True)
            image = bpy.data.images.load(str(path))
            try:
                return tuple(image.pixels[:])
            finally:
                bpy.data.images.remove(image)

        first = render(1)
        second = render(2)
        repeated = render(1)
        assert first == repeated, 'The same frame did not reproduce the same samples'
        difference = max(abs(a - b) for a, b in zip(first, second))
        assert difference > 0.01, f'Consecutive frames reused the same samples (max delta: {difference})'
        print(f'EEVEE frame sampling repeatable; adjacent frame max pixel delta: {difference:.4f}')


if __name__ == '__main__':
    main()
