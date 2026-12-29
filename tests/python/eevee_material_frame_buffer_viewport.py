# SPDX-License-Identifier: GPL-2.0-or-later
"""Interactive EEVEE regression; run Blender without --background.

Usage: blender --factory-startup --python this_file.py -- result.json
Uses the normal 3D viewport, not bpy.ops.render or exported frames.
"""
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import traceback

import bpy


result = Path(sys.argv[sys.argv.index('--') + 1])
bpy.context.preferences.view.show_splash = False
scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.view_settings.view_transform = 'Standard'
scene.eevee.use_taa_reprojection = True
scene.sync_mode = 'NONE'
scene.frame_set(1)
for obj in list(bpy.data.objects):
    bpy.data.objects.remove(obj, do_unlink=True)
mesh = bpy.data.meshes.new('Feedback quad')
mesh.from_pydata([(-5, -5, 0), (5, -5, 0), (5, 5, 0), (-5, 5, 0)], [], [(0, 1, 2, 3)])
mesh.update()
obj = bpy.data.objects.new('Feedback quad', mesh)
scene.collection.objects.link(obj)
mat = bpy.data.materials.new('Viewport TAA feedback counter')
mat.use_nodes = True
mesh.materials.append(mat)
nodes, links = mat.node_tree.nodes, mat.node_tree.links
nodes.clear()
read = nodes.new('ShaderNodeReadFrameBuffer')
read.buffer_name = 'viewport counter'
read.inputs['Initial Value'].default_value = .06
add = nodes.new('ShaderNodeMath')
add.operation = 'ADD'
add.inputs[1].default_value = .12
links.new(read.outputs['Value'], add.inputs[0])
write = nodes.new('ShaderNodeSetFrameBuffer')
write.buffer_name = read.buffer_name
links.new(add.outputs[0], write.inputs['Value'])
emission = nodes.new('ShaderNodeEmission')
color = nodes.new('ShaderNodeCombineXYZ')
links.new(read.outputs['Value'], color.inputs['X'])
links.new(color.outputs[0], emission.inputs['Color'])
output = nodes.new('ShaderNodeOutputMaterial')
links.new(emission.outputs[0], output.inputs['Surface'])
cam_data = bpy.data.cameras.new('Test camera')
cam = bpy.data.objects.new('Test camera', cam_data)
scene.collection.objects.link(cam)
cam.location.z = 10
cam_data.type = 'ORTHO'
cam_data.ortho_scale = 3
scene.camera = cam
area = next(a for a in bpy.context.window.screen.areas if a.type == 'VIEW_3D')
space = area.spaces.active
space.region_3d.view_rotation = (1, 0, 0, 0)
space.region_3d.view_location = (0, 0, 0)
space.region_3d.view_distance = 5
space.region_3d.view_perspective = 'ORTHO'
space.overlay.show_overlays = False
space.shading.type = 'RENDERED'
steps = [1, 2, 3, 4, 5, 6, 10, 11]
samples = []
seen = []
errors = []
window = bpy.context.window
tmp = tempfile.TemporaryDirectory()
screenshot = str(Path(tmp.name) / "viewport.png")
start = time.monotonic()


def observe():
    if bpy.context.area != area:
        return
    seen.append(1)


def read_viewport():
    region = next(r for r in area.regions if r.type == 'WINDOW')
    with bpy.context.temp_override(window=window, area=area, region=region):
        assert 'FINISHED' in bpy.ops.screen.screenshot_area(filepath=screenshot)
    image = bpy.data.images.load(screenshot, check_existing=False)
    try:
        w, h = image.size
        pixels = image.pixels[:]
        candidates = [pixels[i] for y in range(h // 5, 4 * h // 5, 5)
                      for x in range(w // 5, 4 * w // 5, 5)
                      if (i := (y * w + x) * 4) >= 0 and pixels[i] > .12
                      and max(pixels[i + 1:i + 3]) < .035]
        if len(candidates) < 50:
            return None
        return sorted(candidates)[len(candidates) // 2]
    finally:
        bpy.data.images.remove(image)


def finish(error):
    result.write_text(json.dumps({'samples': samples, 'frame': scene.frame_current,
                                  'pending_draws': len(seen), 'pending_colors': seen[-8:],
                                  'error': error}, indent=2), encoding='utf-8')
    tmp.cleanup()
    # Exit this dedicated regression process, never the user's Blender session.
    os._exit(1 if error else 0)


def advance():
    if errors or time.monotonic() - start > 40:
        finish(errors[-1] if errors else 'Timed out waiting on viewport draws')
    # Wait for shader compilation, then sample a fixed number of completed viewport draws.
    if len(seen) < 3:
        area.tag_redraw()
        return .06
    try:
        rgb = read_viewport()
    except Exception:
        finish(traceback.format_exc())
    if rgb is None:
        area.tag_redraw()
        return .06
    samples.append([scene.frame_current, rgb])
    seen.clear()
    if len(samples) == len(steps):
        values = [p[1] for p in samples]
        err = None
        if not all(b - a > .015 for a, b in zip(values[:5], values[1:6])):
            err = 'Feedback did not grow every consecutive frame with TAA enabled'
        elif abs(values[6] - values[0]) > .04 or values[7] - values[6] < .035:
            err = 'Invalid gap reset or first step after reset'
        finish(err)
    scene.frame_set(steps[len(samples)])
    area.tag_redraw()
    return .06


bpy.types.SpaceView3D.draw_handler_add(observe, (), 'WINDOW', 'POST_PIXEL')
bpy.app.timers.register(advance, first_interval=.1)
