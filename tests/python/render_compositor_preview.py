# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Interactive Render Result regression. Run in an independent factory-startup Blender:

blender --factory-startup --python-exit-code 1 -P render_compositor_preview.py -- /new/test-dir
"""

import os
from pathlib import Path
import sys
import time
import traceback

import bpy


directory = Path(sys.argv[sys.argv.index("--") + 1]).resolve()
directory.mkdir(parents=True, exist_ok=False)
count = 22
bpy.context.preferences.view.show_splash = False
scene = bpy.context.scene
scene.render.engine = "BLENDER_EEVEE"
scene.eevee.taa_render_samples = 64
scene.eevee.use_dlss_render = False
scene.render.compositor_device = "CPU"
scene.render.use_compositing = True
scene.render.use_sequencer = False
scene.render.resolution_percentage = 100
scene.render.resolution_x = 640
scene.render.resolution_y = 360
scene.render.image_settings.file_format = "PNG"
scene.render.save_output = True
scene.view_settings.view_transform = "Standard"
scene.frame_start, scene.frame_end = 1, count
bpy.context.preferences.view.render_display_type = "WINDOW"
bpy.data.objects["Cube"].hide_render = True
scene.world.node_tree.nodes["Background"].inputs[0].default_value = (1, 0, 0, 1)
scene.world.node_tree.nodes["Background"].inputs[1].default_value = 1.0
tree = bpy.data.node_groups.new("Preview probe", "CompositorNodeTree")
scene.compositor_effects.clear()
scene.compositor_effects.new("Preview").node_group = tree
tree.interface.new_socket(name="Image", in_out="OUTPUT", socket_type="NodeSocketColor")
rl = tree.nodes.new("CompositorNodeRLayers")
split = tree.nodes.new("CompositorNodeSeparateColor")
merge = tree.nodes.new("CompositorNodeCombineColor")
out = tree.nodes.new("NodeGroupOutput")
tree.links.new(rl.outputs["Image"], split.inputs[0])
tree.links.new(split.outputs[0], merge.inputs[1])
tree.links.new(merge.outputs[0], out.inputs[0])

job = 0
written = 0
pending = None
finished = None
start = time.perf_counter()
shots = []


def on_write(*_):
    global written
    written += 1


def on_complete(*_):
    global finished
    finished = time.perf_counter()


def observe():
    global pending
    if not bpy.context.space_data.is_render_viewer:
        return
    # Skip the first frame: the engine can display progress before any composite exists.
    if 2 <= written < count and finished is None:
        pending = (bpy.context.window, bpy.context.area, bpy.context.region, written)


def pixel(path):
    image = bpy.data.images.load(str(path), check_existing=False)
    try:
        w, h = image.size
        index = 4 * ((h // 2) * w + w // 2)
        return tuple(round(c, 2) for c in image.pixels[index:index + 3])
    finally:
        bpy.data.images.remove(image)


def launch():
    global job, finished, written, pending
    job += 1
    written = 0
    finished = pending = None
    shots.clear()
    if job == 2:
        tree.links.remove(merge.inputs[1].links[0])
        tree.links.new(split.outputs[0], merge.inputs[2])
    scene.render.filepath = str(directory / f"job{job}_")
    result = bpy.ops.render.render("INVOKE_DEFAULT", animation=True)
    assert result == {"RUNNING_MODAL"}, result


def verify():
    target = (0, 1, 0) if job == 1 else (0, 0, 1)
    assert written == count, written
    for frame in range(1, count + 1):
        path = directory / f"job{job}_{frame:04}.png"
        assert pixel(path) == target, path
    colors = [pixel(path) for path in shots]
    print("PREVIEW", job, "written", written, "redraw samples", len(colors), "RGB", colors, flush=True)
    assert len(colors) >= 3, "Not enough window redraws to check animation preview"
    assert all(c == target for c in colors), (job, target, colors)


def tick():
    global pending
    try:
        if time.perf_counter() - start > 120:
            raise TimeoutError((job, written))
        if job == 0:
            launch()
        elif pending:
            win, area, region, frame = pending
            pending = None
            path = directory / f"view{job}_{len(shots):03}_{frame:03}.png"
            with bpy.context.temp_override(window=win, area=area, region=region):
                bpy.ops.screen.screenshot_area(filepath=str(path))
            shots.append(path)
        elif finished and not bpy.app.is_job_running("RENDER"):
            verify()
            if job == 2:
                print("Render preview passed", flush=True)
                bpy.ops.wm.quit_blender()
                return None
            launch()
        return 0.025
    except Exception:
        traceback.print_exc()
        os._exit(1)


bpy.app.handlers.render_write.append(on_write)
bpy.app.handlers.render_complete.append(on_complete)
bpy.types.SpaceImageEditor.draw_handler_add(observe, (), "WINDOW", "POST_PIXEL")
bpy.app.timers.register(tick, first_interval=0.35)
