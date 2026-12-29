# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check the independent EEVEE viewport and final render DLSS settings."""

from pathlib import Path
import tempfile

import bpy


def main():
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    settings = scene.eevee
    qualities = ('DLAA', 'QUALITY', 'BALANCED', 'PERFORMANCE', 'ULTRA_PERFORMANCE')

    for mode in ('viewport', 'render'):
        enable = f'use_dlss_{mode}'
        quality = f'dlss_{mode}_quality'
        assert enable in settings.bl_rna.properties, f'Missing EEVEE RNA property: {enable}'
        assert getattr(settings, enable) is False, f'{enable} should default to disabled'
        assert tuple(settings.bl_rna.properties[quality].enum_items.keys()) == qualities
        assert getattr(settings, quality) == 'QUALITY'

    settings.use_dlss_viewport = True
    settings.dlss_viewport_quality = 'BALANCED'
    assert settings.use_dlss_render is False
    assert settings.dlss_render_quality == 'QUALITY'

    settings.use_dlss_render = True
    settings.dlss_render_quality = 'PERFORMANCE'
    assert settings.use_dlss_viewport is True
    assert settings.dlss_viewport_quality == 'BALANCED'
    settings.use_dlss_viewport = False
    assert settings.use_dlss_render is True

    settings.dlss_viewport_quality = 'DLAA'
    settings.dlss_render_quality = 'ULTRA_PERFORMANCE'
    with tempfile.TemporaryDirectory() as directory:
        filepath = str(Path(directory) / 'eevee_dlss.blend')
        bpy.ops.wm.save_as_mainfile(filepath=filepath)
        bpy.ops.wm.open_mainfile(filepath=filepath)
        settings = bpy.context.scene.eevee
        assert settings.use_dlss_viewport is False
        assert settings.dlss_viewport_quality == 'DLAA'
        assert settings.use_dlss_render is True
        assert settings.dlss_render_quality == 'ULTRA_PERFORMANCE'


if __name__ == '__main__':
    main()
