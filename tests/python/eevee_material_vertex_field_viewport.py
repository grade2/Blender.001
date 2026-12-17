# SPDX-License-Identifier: GPL-2.0-or-later
"""Numerical EEVEE regression using a real rendered 3D viewport.

Usage: blender --factory-startup --python this_file.py -- result.json
Do not run with --background. The dedicated Blender process exits with the result.
"""

import json
import os
from pathlib import Path
from statistics import median
import sys
import tempfile
import time
import traceback

import bpy
from bpy_extras.view3d_utils import location_3d_to_region_2d


bpy.context.preferences.view.show_splash = False
result = Path(sys.argv[sys.argv.index('--') + 1])
CURRENT = '--current' in sys.argv[sys.argv.index('--') + 2:]
samples = {}
GLOBAL = 'ShaderNodeVertexFieldStatistics'
LOCAL = 'ShaderNodeVertexFieldNeighborhood'
FIELD = 'Previous vertex values'
DISPLAY_BIAS = .10
DISPLAY_SCALE = .8
PIXEL_TOLERANCE = .025

# Quad values in mesh index order: 1/8, 2/8, 3/8, 4/8. Vertex 0 is
# adjacent to 1 and 3, but not to 2 (the opposite corner of the quad).
# Count and Difference Sum distinguish a real edge ring from triangulated adjacency.
CASES = (
    (GLOBAL, ('Min', 'Max', 'Mean'), (.125, .5, .3125), (-1.25, 1.25, 0)),
    (GLOBAL, ('Count', 'Valid'), (4, 1, 0), (1.25, 1.25, 0)),
    (LOCAL, ('Count', 'Difference Sum', 'Valid'), (2, .5, 1), (-1.25, -1.25, 0)),
    (LOCAL, ('Min', 'Max', 'Mean'), (.25, .5, .375), (1.25, -1.25, 0)),
)
FRAMES = (1, 2, 3, 10, 11, 12)


def finish(error):
    result.write_text(json.dumps({'samples': samples, 'error': error}, indent=2), encoding='utf-8')
    os._exit(1 if error else 0)


def setup():
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.display_settings.display_device = 'sRGB'
    scene.view_settings.view_transform = 'Standard'
    scene.render.dither_intensity = 0
    scene.eevee.use_taa_reprojection = True
    scene.sync_mode = 'NONE'
    for obj in list(scene.objects):
        bpy.data.objects.remove(obj, do_unlink=True)

    probes = []
    for node_type, outputs, _, position in CASES:
        mat = bpy.data.materials.new(f'{node_type}: {", ".join(outputs)}')
        mat.use_nodes = True
        nodes, links = mat.node_tree.nodes, mat.node_tree.links
        nodes.clear()
        assert getattr(bpy.types, node_type, None) is not None, f'{node_type} is not registered'
        field = nodes.new(node_type)
        field.buffer_name = FIELD
        if CURRENT:
            field.frame_source = 'CURRENT'
        for name in ('Min', 'Max', 'Mean', 'Count', 'Valid') + (('Difference Sum',) if node_type == LOCAL else ()):
            assert field.outputs[name].type == ('INT' if name == 'Count' else 'VALUE'), name

        def multiply_add(value, scale, bias):
            node = nodes.new('ShaderNodeMath')
            node.operation = 'MULTIPLY_ADD'
            links.new(value, node.inputs[0])
            node.inputs[1].default_value = scale
            node.inputs[2].default_value = bias
            return node.outputs[0]

        info = nodes.new('ShaderNodeVertexInfo')
        write = nodes.new('ShaderNodeSetFrameBuffer')
        write.buffer_name = FIELD
        links.new(multiply_add(info.outputs['Vertex Index'], .125, .125), write.inputs['Value'])

        display = nodes.new('ShaderNodeCombineXYZ')
        for socket in display.inputs:
            socket.default_value = DISPLAY_BIAS
        for name, socket in zip(outputs, display.inputs):
            value = field.outputs[name]
            if node_type == LOCAL:
                # Evaluate in vertex domain; the surface probes vertex 0 in the next frame.
                write = nodes.new('ShaderNodeSetFrameBuffer')
                write.buffer_name = 'Local ' + name
                links.new(value, write.inputs['Value'])
                read = nodes.new('ShaderNodeReadFrameBuffer')
                read.buffer_name = write.buffer_name
                if CURRENT:
                    read.frame_source = 'CURRENT'
                read.address_mode = 'INDEX'
                read.inputs['Index'].default_value = 0
                value = read.outputs['Value']
            # Keep Valid below the display ceiling and make zero distinct from the background.
            scale = DISPLAY_SCALE / 8 if name == 'Count' else DISPLAY_SCALE
            links.new(multiply_add(value, scale, DISPLAY_BIAS), socket)

        emission = nodes.new('ShaderNodeEmission')
        links.new(display.outputs[0], emission.inputs['Color'])
        output = nodes.new('ShaderNodeOutputMaterial')
        links.new(emission.outputs[0], output.inputs['Surface'])

        mesh = bpy.data.meshes.new(mat.name)
        mesh.from_pydata([(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)], [], [(0, 1, 2, 3)])
        mesh.update()
        mesh.materials.append(mat)
        obj = bpy.data.objects.new(mat.name, mesh)
        scene.collection.objects.link(obj)
        obj.location = position
        probes.append(obj)

    window = bpy.context.window
    area = next(area for area in window.screen.areas if area.type == 'VIEW_3D')
    space = area.spaces.active
    space.region_3d.view_rotation = (1, 0, 0, 0)
    space.region_3d.view_location = (0, 0, 0)
    space.region_3d.view_distance = 8
    space.region_3d.view_perspective = 'ORTHO'
    space.overlay.show_overlays = False
    space.show_gizmo = False
    space.shading.type = 'RENDERED'
    scene.frame_set(FRAMES[0])
    return scene, window, area, probes


def read_viewport(window, area, probes, screenshot):
    region = next(region for region in area.regions if region.type == 'WINDOW')
    with bpy.context.temp_override(window=window, area=area, region=region):
        assert 'FINISHED' in bpy.ops.screen.screenshot_area(filepath=screenshot)
    image = bpy.data.images.load(screenshot, check_existing=False)
    try:
        image.colorspace_settings.name = 'Non-Color'
        width, height = image.size
        pixels = image.pixels[:]
        colors = []
        for obj in probes:
            x, y = location_3d_to_region_2d(region, area.spaces.active.region_3d, obj.location)
            x = round((x + region.x - area.x) * width / area.width)
            y = round((y + region.y - area.y) * height / area.height)
            assert 2 <= x < width - 2 and 2 <= y < height - 2, (obj.name, x, y, width, height)
            patch = [(row * width + col) * 4 for row in range(y - 2, y + 3) for col in range(x - 2, x + 3)]
            colors.append(tuple(median(pixels[i + c] for i in patch) for c in range(3)))
        return colors
    finally:
        bpy.data.images.remove(image)


def display_rgb(outputs, values):
    # Standard view transform, sRGB display, encoded as screenshot bytes.
    linear = tuple(DISPLAY_BIAS + DISPLAY_SCALE * (value / 8 if name == 'Count' else value)
                   for name, value in zip(outputs, values))
    return tuple(1.055 * value ** (1.0 / 2.4) - .055
                 for value in linear + (DISPLAY_BIAS,) * (3 - len(linear)))


def check_samples():
    for index, frame in enumerate(FRAMES):
        for (node_type, outputs, values, _), actual in zip(CASES, samples[frame]):
            # Global is visible as soon as the source history exists. The local
            # probe reads the vertex writer's result one additional frame later.
            valid = CURRENT or index % 3 >= (1 if node_type == GLOBAL else 2)
            expected = display_rgb(outputs, values if valid else (0, 0, 0))
            assert all(abs(a - b) <= PIXEL_TOLERANCE for a, b in zip(actual, expected)), (
                f'Frame {frame}, {node_type} {outputs}: got {actual}, expected {expected}')


def run():
    scene, window, area, probes = setup()
    temp = tempfile.TemporaryDirectory()
    screenshot = str(Path(temp.name) / 'viewport.png')
    start = time.monotonic()
    draws = 0

    def observe():
        nonlocal draws
        if bpy.context.area == area:
            draws += 1

    def advance():
        nonlocal draws
        try:
            assert time.monotonic() - start < 45, 'Timed out waiting for rendered viewport draws'
            if draws >= 3:
                rgb = read_viewport(window, area, probes, screenshot)
                if not samples:
                    # Wait until all materials have compiled and rendered their first frame.
                    expected = [display_rgb(outputs, values if CURRENT else (0, 0, 0))
                                for _, outputs, values, _ in CASES]
                    if any(any(abs(a - b) > PIXEL_TOLERANCE for a, b in zip(color, target))
                           for color, target in zip(rgb, expected)):
                        area.tag_redraw()
                        return .06
                samples[scene.frame_current] = rgb
                if len(samples) == len(FRAMES):
                    check_samples()
                    temp.cleanup()
                    finish(None)
                draws = 0
                scene.frame_set(FRAMES[len(samples)])
            area.tag_redraw()
            return .06
        except Exception:
            temp.cleanup()
            finish(traceback.format_exc())

    bpy.types.SpaceView3D.draw_handler_add(observe, (), 'WINDOW', 'POST_PIXEL')
    bpy.app.timers.register(advance, first_interval=.1)


try:
    run()
except Exception:
    finish(traceback.format_exc())
