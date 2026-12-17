# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE stencil face culling and camera-space distance limits.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import runpy
import tempfile


stencil = runpy.run_path(str(Path(__file__).with_name("eevee_instance_stencil.py")))
check_render = stencil['check_render']
HAIR = stencil['HAIR']
BLENDED = (0.5, 0.0, 0.5)


def check_culling(scene, writer, tester, filepath):
    # Put hair and a blocker on both sides of the eye at Z = -4. Only the camera moves.
    for name, dz in (('Hair', -2), ('Blocker', -4)):
        other = scene.objects[name].copy()
        other.location.z += dz
        scene.collection.objects.link(other)

    camera = scene.camera
    camera.location.z = -8
    camera.rotation_euler.x = math.pi
    check_render(scene, filepath, 'Rear camera, default (eye leaks through hair)', BLENDED)
    tester.use_back_faces_only = True
    check_render(scene, filepath, 'Rear camera, legacy back faces only', BLENDED)
    assert tester.cull_mode == 'FRONT'
    tester.use_back_faces_only = False
    assert tester.cull_mode == writer.cull_mode == 'NONE'

    for rear in (True, False):
        side = 'Rear' if rear else 'Front'
        camera.location.z = -8 if rear else 0
        camera.rotation_euler.x = math.pi if rear else 0
        for node in (tester, writer):
            for mode, culled in (('BACK', rear), ('FRONT', not rear)):
                node.cull_mode = mode
                assert node.use_back_faces_only == (mode == 'FRONT')
                label = f'{side} camera, {node.stencil_mode} cull {mode}'
                check_render(scene, filepath, label, HAIR if culled else BLENDED)
            node.cull_mode = 'NONE'


def check_distance(scene, tester, filepath):
    assert tester.stencil_max_distance == 0.0
    # Offset just the TEST instance, keeping the native green eye behind the opaque hair.
    tree = tester.id_data
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    position = tree.nodes.new('ShaderNodeVectorMath')
    position.operation = 'ADD'
    tree.links.new(geometry.outputs['Position'], position.inputs[0])
    tree.links.new(position.outputs['Vector'], tester.inputs['Position'])

    # Widen the field of view so the off-axis probe distinguishes ray length from view Z.
    for projection in ('ORTHO', 'PERSP'):
        scene.camera.data.type = projection
        if projection == 'PERSP':
            scene.camera.data.lens = 10
            # The nearer blocker must stay narrower to leave the exposed eye probe clear.
            scene.objects['Blocker'].scale.x = 2
            scene.objects['Hair'].scale.x = 3
            scene.objects['Eye'].scale.x = 3
        # The writer is at Z = -3. Exercise both signs of the difference.
        for dz, gap in ((0.0, 1.0), (1.5, 0.5)):
            position.inputs[1].default_value = (0, 0, dz)
            for limit, expected in ((0.96 * gap, HAIR), (1.04 * gap, BLENDED), (0.0, BLENDED)):
                tester.stencil_max_distance = limit
                label = f'{projection}, TEST Z = {-4 + dz}, limit = {limit}'
                check_render(scene, filepath, label, expected)


def main():
    scene, writer, _, tester, _ = stencil['make_scene']()
    writer.stencil_mode = 'WRITE'
    tester.stencil_mode = 'TEST'
    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'stencil_depth.exr'
        check_culling(scene, writer, tester, filepath)
        check_distance(scene, tester, filepath)


if __name__ == '__main__':
    main()
