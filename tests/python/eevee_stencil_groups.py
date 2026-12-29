# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE Instance Output stencil root isolation and TEST queue order.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

from pathlib import Path
import runpy
import tempfile

import bpy


helpers = runpy.run_path(str(Path(__file__).with_name('eevee_instance_stencil.py')))
check_render = helpers['check_render']


def check_roots(filepath):
    scene, writer, _, tester, _ = helpers['make_scene']()
    writer.stencil_mode = 'WRITE'
    tester.stencil_mode = 'TEST'
    writer.stencil_reference = tester.stencil_reference = 255
    root_a = bpy.data.objects.new('Character A', None)
    root_b = bpy.data.objects.new('Character B', None)
    scene.collection.objects.link(root_a)
    scene.collection.objects.link(root_b)
    scene.objects['Hair'].parent = root_a
    scene.objects['Eye'].parent = root_b

    overlay = (0.5, 0.0, 0.5)
    assert not writer.use_stencil_root and not tester.use_stencil_root
    check_render(scene, filepath, 'Global across roots', overlay)
    writer.use_stencil_root = tester.use_stencil_root = True
    check_render(scene, filepath, 'Separate roots', helpers['HAIR'])

    # Immediate parents still differ; only the top-level ancestor matches.
    root_b.parent = root_a
    check_render(scene, filepath, 'Shared root', overlay)
    tester.stencil_reference = 127
    check_render(scene, filepath, 'Shared root, different references', helpers['HAIR'])
    tester.stencil_reference = 255
    tester.use_stencil_root = False
    check_render(scene, filepath, 'Rooted WRITE only', helpers['HAIR'])
    writer.use_stencil_root = False
    tester.use_stencil_root = True
    check_render(scene, filepath, 'Rooted TEST only', helpers['HAIR'])


def check_queue(filepath):
    scene, writer, _, red, _ = helpers['make_scene']()
    writer.stencil_mode = 'WRITE'
    red.stencil_mode = 'TEST'

    # Add a second half-transparent TEST behind the eye in the covered strip.
    tree = helpers['make_quad'](scene, 'Second Eye', -1, 0, -5, helpers['EYE'])
    mix = tree.nodes.new('ShaderNodeMixShader')
    mix.inputs[0].default_value = 0.5
    tree.links.new(tree.nodes.new('ShaderNodeBsdfTransparent').outputs[0], mix.inputs[1])
    tree.links.new(helpers['emission'](tree, (0.0, 1.0, 0.0)), mix.inputs[2])
    green, _ = helpers['make_zone'](tree, mix.outputs[0])
    green.stencil_mode = 'TEST'

    prop = red.bl_rna.properties['stencil_queue']
    assert (prop.hard_min, prop.hard_max) == (0, 255)
    assert red.stencil_queue == green.stencil_queue == 0
    green.stencil_queue = 255
    check_render(scene, filepath, 'Red then green over blue', (0.25, 0.5, 0.25))
    red.stencil_queue, green.stencil_queue = green.stencil_queue, red.stencil_queue
    check_render(scene, filepath, 'Green then red over blue', (0.5, 0.25, 0.25))


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'stencil_groups.exr'
        check_roots(filepath)
        check_queue(filepath)
