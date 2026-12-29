# SPDX-License-Identifier: GPL-2.0-or-later

"""Run with Blender --background --factory-startup --python-exit-code 1 --python <script>."""

from pathlib import Path
import tempfile

import bpy


def test_repeat_sockets():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.render.resolution_x = scene.render.resolution_y = 32
    scene.render.resolution_percentage = 100
    scene.eevee.taa_render_samples = 1
    bpy.ops.object.camera_add(location=(0, 0, 3))
    scene.camera = bpy.context.object
    scene.camera.data.type = "ORTHO"
    scene.camera.data.ortho_scale = 1
    bpy.ops.mesh.primitive_plane_add()
    material = bpy.data.materials.new("Repeat zone sockets")
    bpy.context.object.data.materials.append(material)
    tree = material.node_tree
    tree.nodes.clear()
    create = tree.nodes.new
    link = tree.links.new

    start = create("GeometryNodeRepeatInput")
    end = create("GeometryNodeRepeatOutput")
    assert start.pair_with_output(end)
    end.repeat_items.clear()
    end.repeat_items.new("VECTOR", "Direction")
    end.repeat_items.new("FLOAT", "Sum")
    start.inputs["Iterations"].default_value = 3
    start.inputs["Sum"].default_value = 0.125
    link(create("ShaderNodeNewGeometry").outputs["Normal"], start.inputs["Direction"])
    link(start.outputs["Direction"], end.inputs["Direction"])

    # The plane normal is +Z. Each iteration adds 0.25 to the initial 0.125.
    separate = create("ShaderNodeSeparateXYZ")
    link(start.outputs["Direction"], separate.inputs[0])
    add = create("ShaderNodeMath")
    add.operation = "MULTIPLY_ADD"
    link(separate.outputs["Z"], add.inputs[0])
    add.inputs[1].default_value = 0.25
    link(start.outputs["Sum"], add.inputs[2])
    link(add.outputs[0], end.inputs["Sum"])
    emission = create("ShaderNodeEmission")
    link(end.outputs["Sum"], emission.inputs["Color"])
    link(emission.outputs[0], create("ShaderNodeOutputMaterial").inputs["Surface"])

    with tempfile.TemporaryDirectory() as directory:
        scene.render.image_settings.file_format = "OPEN_EXR"
        scene.render.filepath = str(Path(directory) / "repeat.exr")
        bpy.ops.render.render(write_still=True)
        image = bpy.data.images.load(scene.render.filepath)
        try:
            offset = (16 * 32 + 16) * 4
            rgb = image.pixels[offset:offset + 3]
            assert all(abs(value - 0.875) < 0.002 for value in rgb), rgb
            print("Repeat zone RGB:", rgb, flush=True)
        finally:
            bpy.data.images.remove(image)


if __name__ == "__main__":
    test_repeat_sockets()
