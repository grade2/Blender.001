# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

"""Regression test for EEVEE blended glossy screen-space reflections."""

import math
from pathlib import Path
import tempfile

import bpy
from bpy_extras.object_utils import world_to_camera_view


EXTENT = (96, 96)
ROI_HALF_SIZE = 16
ROUGHNESS_VALUES = (0.02, 0.35)
SAMPLES = 64


def glossy_blended_material():
    material = bpy.data.materials.new("Blended pure glossy receiver")
    material.use_nodes = True
    nodes = material.node_tree.nodes
    nodes.clear()
    glossy = nodes.new("ShaderNodeBsdfGlossy")
    glossy.name = "GGX glossy closure"
    glossy.inputs["Color"].default_value = (1.0, 1.0, 1.0, 1.0)
    glossy.inputs["Roughness"].default_value = ROUGHNESS_VALUES[0]
    output = nodes.new("ShaderNodeOutputMaterial")
    material.node_tree.links.new(glossy.outputs["BSDF"], output.inputs["Surface"])
    # Keep the receiver in the blended path while its closure has alpha 1.
    material.diffuse_color = (1.0, 1.0, 1.0, 1.0)
    if hasattr(material, "surface_render_method"):
        material.surface_render_method = "BLENDED"
    return material, glossy


def transparent_material(name):
    material = bpy.data.materials.new(name)
    material.use_nodes = True
    nodes = material.node_tree.nodes
    nodes.clear()
    transparent = nodes.new("ShaderNodeBsdfTransparent")
    output = nodes.new("ShaderNodeOutputMaterial")
    material.node_tree.links.new(transparent.outputs[0], output.inputs["Surface"])
    if hasattr(material, "surface_render_method"):
        material.surface_render_method = "BLENDED"
    return material


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.eevee.taa_render_samples = SAMPLES
    scene.eevee.use_raytracing = True
    scene.eevee.ray_tracing_method = "SCREEN"
    scene.eevee.ray_tracing_options.resolution_scale = "1"
    scene.eevee.ray_tracing_options.screen_trace_quality = 1.0
    scene.eevee.ray_tracing_options.screen_trace_thickness = 1.0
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
    world.node_tree.nodes["Background"].inputs["Color"].default_value = (0, 0, 0, 1)
    world.node_tree.nodes["Background"].inputs["Strength"].default_value = 0.0
    scene.world = world

    bpy.ops.object.camera_add(location=(0, 0, 6))
    camera = bpy.context.object
    camera.data.type = "ORTHO"
    camera.data.ortho_scale = 1.75
    scene.camera = camera

    bpy.ops.mesh.primitive_plane_add(
        size=0.4, location=(-0.45, -0.55, 0.15), rotation=(0, math.pi / 6, 0))
    receiver = bpy.context.object
    receiver.name = "Blended pure glossy receiver"
    material, glossy = glossy_blended_material()
    receiver.data.materials.append(material)

    # Transparent layers exercise the blended depth path in front of the receiver.
    layer_material = transparent_material("Overlapping transparent layer")
    for index, z in enumerate((0.24, 0.32)):
        bpy.ops.mesh.primitive_plane_add(
            size=0.32, location=(-0.45, -0.55, z), rotation=(0, math.pi / 6, 0))
        layer = bpy.context.object
        layer.name = f"Transparent layer {index + 1}"
        layer.data.materials.append(layer_material)

    bpy.ops.mesh.primitive_cube_add(size=2, location=(0.25, -0.55, 0.44))
    target = bpy.context.object
    target.name = "On-screen opaque emissive target"
    target.scale = (0.24, 0.20, 0.10)
    emission = bpy.data.materials.new("Opaque green emission")
    emission.use_nodes = True
    shader = emission.node_tree.nodes.get("Principled BSDF")
    shader.inputs["Base Color"].default_value = (0.0, 1.0, 0.0, 1.0)
    shader.inputs["Emission Color"].default_value = (0.0, 1.0, 0.0, 1.0)
    shader.inputs["Emission Strength"].default_value = 8.0
    target.data.materials.append(emission)
    return scene, receiver, glossy


def render_pixels(scene, path):
    scene.render.filepath = str(path)
    assert bpy.ops.render.render(write_still=True) == {"FINISHED"}
    image = bpy.data.images.load(str(path))
    try:
        assert tuple(image.size) == EXTENT and image.channels == 4
        pixels = tuple(image.pixels[:])
    finally:
        bpy.data.images.remove(image)
    assert all(math.isfinite(channel) for channel in pixels), path.name
    return pixels


def receiver_region(scene, receiver, pixels):
    width, height = EXTENT
    center = world_to_camera_view(scene, scene.camera, receiver.matrix_world.translation)
    cx, cy = int(center.x * width), int(center.y * height)
    values = []
    for y in range(cy - ROI_HALF_SIZE, cy + ROI_HALF_SIZE):
        for x in range(cx - ROI_HALF_SIZE, cx + ROI_HALF_SIZE):
            index = 4 * (y * width + x)
            values.append(pixels[index:index + 3])
    return values


def green_footprint(values):
    signal = [rgb[1] - max(rgb[0], rgb[2]) for rgb in values]
    peak = max(signal)
    assert peak > 0.05, peak
    threshold = 0.2 * peak
    return sum(value > threshold for value in signal), peak


def main():
    scene, receiver, glossy = make_scene()
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        footprints = {}
        for roughness in ROUGHNESS_VALUES:
            glossy.inputs["Roughness"].default_value = roughness
            pixels = render_pixels(scene, root / f"roughness_{roughness:.2f}.exr")
            values = receiver_region(scene, receiver, pixels)
            footprints[roughness] = green_footprint(values)

        scene.eevee.use_raytracing = False
        pixels = render_pixels(scene, root / "screen_off.exr")
        values = receiver_region(scene, receiver, pixels)
        assert max(rgb[1] - max(rgb[0], rgb[2]) for rgb in values) < 0.02

    low_roughness = footprints[ROUGHNESS_VALUES[0]]
    high_roughness = footprints[ROUGHNESS_VALUES[1]]
    print("EEVEE blended glossy SSR roughness:", {
        "samples": SAMPLES,
        "alpha": 1.0,
        "footprints": footprints,
    }, flush=True)
    assert high_roughness[0] > low_roughness[0], (
        "Roughness must widen the reflected spatial footprint, "
        f"not only change energy: {footprints}"
    )


if __name__ == "__main__":
    main()
