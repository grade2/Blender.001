# SPDX-License-Identifier: GPL-2.0-or-later
"""EEVEE transparency noise settings contract (run in factory background Blender)."""

from pathlib import Path
import tempfile

import bpy


PROPERTY = 'transparency_dither_noise'
MODES = ('HASH', 'BLUE_NOISE', 'STBN')


def main():
    settings = bpy.context.scene.eevee
    prop = settings.bl_rna.properties.get(PROPERTY)
    assert prop is not None, 'EEVEE transparency noise selector is not registered'
    assert tuple(item.identifier for item in prop.enum_items) == MODES
    assert getattr(settings, PROPERTY) == 'HASH'

    with tempfile.TemporaryDirectory() as directory:
        for mode in MODES:
            setattr(bpy.context.scene.eevee, PROPERTY, mode)
            path = str(Path(directory) / (mode + '.blend'))
            bpy.ops.wm.save_as_mainfile(filepath=path)
            bpy.ops.wm.open_mainfile(filepath=path)
            assert getattr(bpy.context.scene.eevee, PROPERTY) == mode
    print('EEVEE transparency noise settings contract passed')


if __name__ == '__main__':
    main()
