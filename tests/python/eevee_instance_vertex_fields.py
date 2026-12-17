# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Render shared Vertex fields in EEVEE Instance Output zones."""

from pathlib import Path
import runpy
import tempfile

import bpy


base = runpy.run_path(str(Path(__file__).with_name("eevee_instance_output.py")))
STEP = base["STEP"]
NATIVE = base["NATIVE_RGB"]
scale_add = base["scale_add"]


def field(tree, kind, name, frame="CURRENT", index=None):
    node = tree.nodes.new("ShaderNode" + kind)
    node.buffer_name = name
    node.frame_source = frame
    if index is not None:
        node.address_mode = "INDEX"
        node.inputs["Index"].default_value = index
    return node.outputs


def write(tree, name, value):
    node = tree.nodes.new("ShaderNodeSetFrameBuffer")
    node.buffer_name = name
    tree.links.new(value, node.inputs["Value"])


def zone(tree, offset, channels):
    count, _, surface, _, bias = base["make_zone"](tree)
    color = surface.node.inputs["Color"].links[0].from_node
    for socket, value in zip(color.inputs, channels):
        tree.links.new(value, socket)
    if isinstance(offset, bpy.types.NodeSocket):
        tree.links.new(scale_add(tree, offset, 2 * STEP, bias.default_value), bias)
    else:
        bias.default_value += offset * STEP
    return count


def check(scene, slots):
    with tempfile.TemporaryDirectory() as tmp:
        actual = base["render_samples"](scene, Path(tmp) / "fields.exr")
    print("Instance field probes:", actual, flush=True)
    for i, color in enumerate(actual):
        expected = NATIVE if i == 0 else slots.get(i - 1)
        if expected is None:
            assert color[3] < .01, (i, color)
        else:
            assert color[3] > .99 and all(abs(a - b) < .02 for a, b in zip(color, expected)), (i, color, expected)


def test_instance_only_consumers():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    index = tree.nodes.new("ShaderNodeVertexInfo").outputs["Vertex Index"]
    ramp = scale_add(tree, index, .125, .125)
    write(tree, "height", ramp)
    write(tree, "other", scale_add(tree, index, 0, .625))
    a = field(tree, "ReadFrameBuffer", "height", index=3)
    b = field(tree, "ReadFrameBuffer", "other", index=2)
    mean = field(tree, "VertexFieldStatistics", "height")["Mean"]
    zone(tree, a["Value"], (a["Value"], b["Value"], mean))
    other = field(tree, "ReadFrameBuffer", "other", index=0)
    value = field(tree, "ReadFrameBuffer", "height", index=1)
    missing = field(tree, "ReadFrameBuffer", "missing", index=0)
    zone(tree, 3, (other["Value"], value["Value"], missing["Valid"]))
    check(scene, {1: (.5, .625, .3125), 3: (.625, .25, 0)})
    ramp.node.inputs[1].default_value = .25
    ramp.node.inputs[2].default_value = .25
    check(scene, {2: (1, .625, .625), 3: (.625, .5, 0)})


def test_instance_index_and_object_isolation():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    # Use the same material and mesh for both objects but different world-space point values.
    source = next(obj for obj in scene.objects if obj.type == "MESH")
    second = source.copy()
    scene.collection.objects.link(second)
    second.location.x += 2 * STEP
    geometry = tree.nodes.new("ShaderNodeNewGeometry")
    x = tree.nodes.new("ShaderNodeSeparateXYZ")
    tree.links.new(geometry.outputs["Position"], x.inputs[0])
    write(tree, "world_x", scale_add(tree, x.outputs["X"], .125, 0))
    count, _, surface, _, _ = base["make_zone"](tree)
    count.default_value = 2
    color = surface.node.inputs["Color"].links[0].from_node
    read = field(tree, "ReadFrameBuffer", "world_x", index=0)
    tree.links.new(count.node.outputs["Index"], read["Value"].node.inputs["Index"])
    tree.links.new(read["Value"], color.inputs["Red"])
    tree.links.new(read["Valid"], color.inputs["Blue"])
    check(scene, {i: ((base["SOURCE"][0] - .5 + i % 2 + (i // 2) * 2 * STEP) * .125, .5, 1)
                  for i in range(4)})


def test_topology_only():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    info = tree.nodes.new("ShaderNodeVertexInfo")
    neighbor = tree.nodes.new("ShaderNodeVertexNeighbor")
    neighbor.inputs["Vertex Index"].default_value = 0
    neighbor.inputs["Neighbor Ordinal"].default_value = 1
    # Point 0 has neighbors 1 and 3. Translate using both topology queries.
    shift = tree.nodes.new("ShaderNodeMath")
    shift.operation = "ADD"
    tree.links.new(info.outputs["Vertex Count"], shift.inputs[0])
    tree.links.new(neighbor.outputs["Neighbor Index"], shift.inputs[1])
    value = tree.nodes.new("ShaderNodeValue").outputs[0]
    value.default_value = .5
    zone(tree, scale_add(tree, shift.outputs[0], .5, -3), (value, value, value))
    check(scene, {1: (.5, .5, .5)})


def test_history_across_count_changes():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    x = tree.nodes.new("ShaderNodeSeparateXYZ")
    tree.links.new(tree.nodes.new("ShaderNodeTexCoord").outputs["Generated"], x.inputs[0])
    write(tree, "height", scale_add(tree, x.outputs["X"], .5, .125))
    local = field(tree, "VertexFieldNeighborhood", "height")
    count = zone(tree, 0, (local["Mean"], local["Valid"], local["Max"]))
    prev = field(tree, "ReadFrameBuffer", "height", "PREVIOUS", 1)
    stats = field(tree, "VertexFieldStatistics", "height", "PREVIOUS")
    ring = field(tree, "VertexFieldNeighborhood", "height", "PREVIOUS")
    zone(tree, 3, (prev["Value"], stats["Mean"], ring["Min"]))
    scene.frame_start, scene.frame_end = 1, 3
    scene.eevee.taa_render_samples = 4

    def set_count(scene, depsgraph=None):
        count.default_value = (1, 2, 0)[scene.frame_current - 1]

    bpy.app.handlers.frame_change_pre.append(set_count)
    try:
        with tempfile.TemporaryDirectory() as tmp:
            scene.render.filepath = str(Path(tmp) / "frame_")
            assert bpy.ops.render.render(animation=True) == {"FINISHED"}
            for frame, layers in enumerate((1, 2, 0), 1):
                image = bpy.data.images.load(str(Path(tmp) / f"frame_{frame:04}.exr"))
                try:
                    for i, point in enumerate(base["PROBES"][1:]):
                        uv = base["world_to_camera_view"](scene, scene.camera, base["Vector"](point))
                        size = base["SIZE"]
                        start = 4 * (int(uv.y * size) * size + int(uv.x * size))
                        pixel = tuple(image.pixels[start:start + 4])
                        expected = (.375, 1, .625, 1) if i < layers else (0, 0, 0, 0)
                        if i == 3:
                            expected = (0, 0, 0, 1) if frame == 1 else (.625, .375, .125, 1)
                        assert all(abs(a - b) < .02 for a, b in zip(pixel, expected)), (frame, i, pixel, expected)
                finally:
                    bpy.data.images.remove(image)
    finally:
        bpy.app.handlers.frame_change_pre.remove(set_count)


if __name__ == "__main__":
    test_instance_only_consumers()
    test_instance_index_and_object_isolation()
    test_topology_only()
    test_history_across_count_changes()
    print("Shared instance vertex fields: PASS", flush=True)
