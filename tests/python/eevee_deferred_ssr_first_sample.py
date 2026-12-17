# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

"""Offline EEVEE SCREEN reflections must be visible from the first render sample."""

import math
from pathlib import Path
import tempfile

import bpy
from bpy_extras.object_utils import world_to_camera_view


EXTENT = (96, 96)
ROI_HALF_SIZE = 8
MIN_GREEN_REFLECTION = 0.05


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.eevee.ray_tracing_method = "SCREEN"
    options = scene.eevee.ray_tracing_options
    options.resolution_scale = "1"
    options.screen_trace_quality = 1.0
    options.screen_trace_thickness = 1.0

    scene.render.resolution_x, scene.render.resolution_y = EXTENT
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.render.use_compositing = False
    scene.render.use_sequencer = False
    scene.render.image_settings.file_format = "OPEN_EXR"
    scene.render.image_settings.color_mode = "RGBA"
    scene.render.image_settings.color_depth = "32"

    world = bpy.data.worlds.new("Black world")
    world.use_nodes = True
    world.node_tree.nodes["Background"].inputs["Strength"].default_value = 0.0
    scene.world = world

    # Match the camera, tilted receiver and target geometry in eevee_blended_ssr.py.
    bpy.ops.object.camera_add(location=(0, 0, 6))
    scene.camera = bpy.context.object
    scene.camera.data.type = "ORTHO"
    scene.camera.data.ortho_scale = 1.75

    bpy.ops.mesh.primitive_plane_add(
        size=0.4, location=(-0.45, -0.55, 0.15), rotation=(0, math.pi / 6, 0))
    receiver = bpy.context.object
    receiver.name = "Deferred glossy receiver"
    material = bpy.data.materials.new("Dithered glossy")
    material.surface_render_method = "DITHERED"
    material.use_nodes = True
    tree = material.node_tree
    tree.nodes.clear()
    glossy = tree.nodes.new("ShaderNodeBsdfGlossy")
    glossy.inputs["Color"].default_value = (1.0, 1.0, 1.0, 1.0)
    glossy.inputs["Roughness"].default_value = 0.02
    output = tree.nodes.new("ShaderNodeOutputMaterial")
    tree.links.new(glossy.outputs["BSDF"], output.inputs["Surface"])
    receiver.data.materials.append(material)

    bpy.ops.mesh.primitive_cube_add(size=2, location=(0.25, -0.55, 0.44))
    target = bpy.context.object
    target.name = "On-screen opaque emissive target"
    target.scale = (0.24, 0.20, 0.10)
    material = bpy.data.materials.new("Opaque green emission")
    material.use_nodes = True
    shader = material.node_tree.nodes["Principled BSDF"]
    shader.inputs["Base Color"].default_value = (0.0, 1.0, 0.0, 1.0)
    shader.inputs["Emission Color"].default_value = (0.0, 1.0, 0.0, 1.0)
    shader.inputs["Emission Strength"].default_value = 8.0
    target.data.materials.append(material)

    bpy.context.view_layer.update()
    return scene, receiver


def render_roi(scene, receiver, path, samples, screen):
    scene.eevee.taa_render_samples = samples
    scene.eevee.use_raytracing = screen
    scene.render.filepath = str(path)
    assert bpy.ops.render.render(write_still=True) == {"FINISHED"}
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == EXTENT and image.channels == 4
        pixels = image.pixels[:]
    finally:
        bpy.data.images.remove(image)

    width, height = EXTENT
    center = world_to_camera_view(scene, scene.camera, receiver.matrix_world.translation)
    cx, cy = int(center.x * width), int(center.y * height)
    # This region lies inside the receiver and does not include the emissive target.
    values = []
    for y in range(cy - ROI_HALF_SIZE, cy + ROI_HALF_SIZE):
        for x in range(cx - ROI_HALF_SIZE, cx + ROI_HALF_SIZE):
            index = 4 * (y * width + x)
            values.append(pixels[index:index + 3])
    assert all(math.isfinite(channel) for rgb in values for channel in rgb), path.name
    return tuple(sum(rgb[channel] for rgb in values) / len(values) for channel in range(3))


def main():
    scene, receiver = make_scene()
    results = {}
    with tempfile.TemporaryDirectory() as directory:
        for samples in (1, 2):
            for screen in (True, False):
                path = Path(directory) / f"{samples}_sample_screen_{'on' if screen else 'off'}.exr"
                results[samples, screen] = render_roi(scene, receiver, path, samples, screen)

    # Check the multi-sample control first so fixture failures are distinguishable
    # from the regression where the first sample has no reflected screen radiance.
    for samples in (2, 1):
        screen_on = results[samples, True]
        screen_off = results[samples, False]
        print(f"EEVEE SCREEN, {samples} sample(s): on={screen_on}, off={screen_off}", flush=True)
        assert screen_on[1] - screen_off[1] > MIN_GREEN_REFLECTION, (
            f"No screen-space reflection at {samples} sample(s): on={screen_on}, off={screen_off}"
        )
        assert screen_on[1] > 2.0 * max(screen_on[0], screen_on[2]), (
            f"Expected a green reflection at {samples} sample(s): on={screen_on}, off={screen_off}"
        )


if __name__ == "__main__":
    main()
