# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Standalone package check: blender -b --factory-startup --python-exit-code 1 -P <file> -- CUDA"""

import sys
import tempfile
from pathlib import Path

import bpy
import numpy as np


def main():
    device = sys.argv[-1]
    assert device in {"CPU", "CUDA", "CUDA+CPU"}
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "CUDA"
    prefs.refresh_devices()
    for item in prefs.devices:
        item.use = item.type in device.split("+")
    assert {item.type for item in prefs.devices if item.use} == set(device.split("+"))
    scene.cycles.device = "CPU" if device == "CPU" else "GPU"
    scene.cycles.samples = 4
    scene.cycles.use_denoising = False
    scene.render.resolution_x = 128
    scene.render.resolution_y = 32
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "OPEN_EXR"
    scene.render.image_settings.color_depth = "32"
    bpy.ops.object.camera_add(location=(0, 0, 5))
    scene.camera = bpy.context.object
    scene.camera.data.type = "ORTHO"
    scene.camera.data.ortho_scale = 4

    # Each material must access its own entry in the device image texture array.
    colors = [(0.9, 0.1, 0.2), (0.2, 0.7, 0.1), (0.3, 0.1, 0.8), (0.6, 0.5, 0.1)]
    for i, rgb in enumerate(colors):
        bpy.ops.mesh.primitive_plane_add(size=1, location=(i - 1.5, 0, 0))
        mat = bpy.data.materials.new(f"Texture {i}")
        bpy.context.object.data.materials.append(mat)
        tree = mat.node_tree
        tree.nodes.clear()
        output = tree.nodes.new("ShaderNodeOutputMaterial")
        emission = tree.nodes.new("ShaderNodeEmission")
        texture = tree.nodes.new("ShaderNodeTexImage")
        image = bpy.data.images.new(mat.name, 8, 8, float_buffer=True)
        image.pixels[:] = (*rgb, 1.0) * 64
        image.update()
        texture.image = image
        tree.links.new(texture.outputs["Color"], emission.inputs["Color"])
        tree.links.new(emission.outputs[0], output.inputs["Surface"])

    with tempfile.TemporaryDirectory() as directory:
        scene.render.filepath = str(Path(directory) / "textures.exr")
        assert bpy.ops.render.render(write_still=True) == {"FINISHED"}
        result = bpy.data.images.load(scene.render.filepath)
        pixels = np.asarray(result.pixels[:]).reshape(32, 128, 4)
        bpy.data.images.remove(result)
        np.testing.assert_allclose(pixels[16, 16::32, :3], colors, atol=1e-4, rtol=0)
    print("Cycles texture check passed:", device)


if __name__ == "__main__":
    main()
