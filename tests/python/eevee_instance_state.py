# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check per-zone, per-instance EEVEE state in a headless EXR sequence.

Run with blender -b --factory-startup --python-exit-code 1 -P this_file.py.
"""

from pathlib import Path
import runpy
import tempfile

import bpy


base = runpy.run_path(str(Path(__file__).with_name("eevee_instance_output.py")))
scale_add = base["scale_add"]


def state_node(tree, kind, name, domain, data_type):
    node = tree.nodes.new("ShaderNode" + kind + "FrameBuffer")
    assert hasattr(node, "domain"), f"{node.bl_idname} lacks domain"
    assert node.domain == "VERTEX", node.bl_idname
    node.domain = domain
    node.buffer_name = name
    node.data_type = data_type
    assert node.domain == domain
    return node


def read(tree, name, *, current=False, index=None, domain="INSTANCE", data_type="FLOAT"):
    node = state_node(tree, "Read", name, domain, data_type)
    assert node.frame_source == "PREVIOUS" and node.address_mode == "CURRENT"
    if current:
        node.frame_source = "CURRENT"
    if index is not None:
        node.address_mode = "INDEX"
        node.inputs["Index"].default_value = index
    return node


def write(tree, name, value, *, domain="INSTANCE", data_type="FLOAT"):
    node = state_node(tree, "Set", name, domain, data_type)
    tree.links.new(value, node.inputs["Vector" if data_type == "VECTOR" else "Value"])


def check_sequence(scene, frames):
    scene.frame_start, scene.frame_end = 1, len(frames)
    scene.eevee.taa_render_samples = 4
    size = base["SIZE"]
    with tempfile.TemporaryDirectory() as tmp:
        scene.render.filepath = str(Path(tmp) / "frame_")
        assert bpy.ops.render.render(animation=True) == {"FINISHED"}
        for frame, slots in enumerate(frames, 1):
            image = bpy.data.images.load(str(Path(tmp) / f"frame_{frame:04}.exr"))
            try:
                assert tuple(image.size) == (size, size) and image.channels == 4
                for i, point in enumerate(base["PROBES"]):
                    uv = base["world_to_camera_view"](scene, scene.camera, base["Vector"](point))
                    start = 4 * (int(uv.y * size) * size + int(uv.x * size))
                    actual = tuple(image.pixels[start:start + 4])
                    rgb = base["NATIVE_RGB"] if i == 0 else slots.get(i - 1)
                    expected = (*rgb, 1) if rgb is not None else (0, 0, 0, 0)
                    assert all(abs(a - b) < .02 for a, b in zip(actual, expected)), (
                        frame, point, actual, expected,
                    )
            finally:
                bpy.data.images.remove(image)


def test_zone_history():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    # Blue is the same named vertex field in both zones, sampled at point 3.
    vertex = tree.nodes.new("ShaderNodeVertexInfo").outputs["Vertex Index"]
    write(tree, "age", scale_add(tree, vertex, .125, .125), domain="VERTEX")

    def zone(offset, initial):
        count, _, surface, _, bias = base["make_zone"](tree)
        bias.default_value += offset * base["STEP"]
        previous = read(tree, "age")
        previous.inputs["Initial Value"].default_value = initial
        delta = scale_add(tree, count.node.outputs["Index"], .0625, .0625)
        add = tree.nodes.new("ShaderNodeMath")
        add.operation = "ADD"
        tree.links.new(previous.outputs["Value"], add.inputs[0])
        tree.links.new(delta, add.inputs[1])
        write(tree, "age", add.outputs[0])
        current = read(tree, "age", current=True)
        shared = read(tree, "age", current=True, index=3, domain="VERTEX")
        color = surface.node.inputs["Color"].links[0].from_node
        tree.links.new(previous.outputs["Value"], color.inputs["Red"])
        tree.links.new(current.outputs["Value"], color.inputs["Green"])
        tree.links.new(shared.outputs["Value"], color.inputs["Blue"])
        return count

    left = zone(0, .125)
    right = zone(2, .375)
    right.default_value = 2

    def grow_left(scene, depsgraph=None):
        if scene.frame_current == 3:
            left.default_value = 2

    def age(initial, index, elapsed):
        step = (index + 1) / 16
        return initial + elapsed * step, initial + (elapsed + 1) * step, .5

    # On frame 3 even the existing left instance must restart, but neither right one may.
    frames = []
    for frame in range(1, 5):
        slots = {2 + i: age(.375, i, frame - 1) for i in range(2)}
        slots[0] = age(.125, 0, (frame - 1) % 2)
        if frame >= 3:
            slots[1] = age(.125, 1, frame - 3)
        frames.append(slots)
    bpy.app.handlers.frame_change_pre.append(grow_left)
    try:
        check_sequence(scene, frames)
    finally:
        bpy.app.handlers.frame_change_pre.remove(grow_left)


def test_current_dependency():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    count, _, surface, _, _ = base["make_zone"](tree)
    count.default_value = 3
    # Create the consumer before its producer. The first component must see
    # instance 2 of the current source layer even when evaluating instance 0.
    fixed = read(tree, "source", current=True, index=2)
    local = read(tree, "source", current=True)
    delta = tree.nodes.new("ShaderNodeCombineXYZ")
    tree.links.new(fixed.outputs["Value"], delta.inputs["X"])
    tree.links.new(local.outputs["Value"], delta.inputs["Y"])
    tree.links.new(scale_add(tree, count.node.outputs["Count"], .0625, 0), delta.inputs["Z"])
    previous = read(tree, "sum", data_type="VECTOR")
    add = tree.nodes.new("ShaderNodeVectorMath")
    add.operation = "ADD"
    tree.links.new(previous.outputs["Vector"], add.inputs[0])
    tree.links.new(delta.outputs["Vector"], add.inputs[1])
    write(tree, "sum", add.outputs["Vector"], data_type="VECTOR")
    write(tree, "source", scale_add(tree, count.node.outputs["Index"], .125, .125))
    current = read(tree, "sum", current=True, data_type="VECTOR")
    tree.links.new(current.outputs["Vector"], surface.node.inputs["Color"])

    check_sequence(scene, [
        {0: (.375, .125, .1875), 1: (.375, .25, .1875), 2: (.375, .375, .1875)},
        {0: (.75, .25, .375), 1: (.75, .5, .375), 2: (.75, .75, .375)},
    ])


def test_zone_socket_and_bounds():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    count, _, surface, _, bias = base["make_zone"](tree)
    count.default_value = 2
    writer = state_node(tree, "Set", "constant", "INSTANCE", "FLOAT")
    writer.inputs["Value"].default_value = .5
    tree.links.new(count.node.outputs["Index"], writer.inputs["Zone"])
    local = read(tree, "constant", current=True)
    invalid = read(tree, "constant", current=True, index=2)
    invalid.inputs["Initial Value"].default_value = .25
    color = surface.node.inputs["Color"].links[0].from_node
    tree.links.new(local.outputs["Value"], color.inputs["Red"])
    tree.links.new(invalid.outputs["Value"], color.inputs["Green"])
    tree.links.new(invalid.outputs["Valid"], color.inputs["Blue"])
    tree.links.new(scale_add(tree, local.outputs["Value"], 2 * base["STEP"], bias.default_value), bias)
    check_sequence(scene, [{1: (.5, .25, 0), 2: (.5, .25, 0)}])


def test_empty_zone_reset():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    count, _, surface, _, _ = base["make_zone"](tree)
    previous = read(tree, "age")
    writer = state_node(tree, "Set", "age", "INSTANCE", "FLOAT")
    tree.links.new(count.node.outputs["Count"], writer.inputs["Zone"])
    tree.links.new(scale_add(tree, previous.outputs["Value"], 1, .25), writer.inputs["Value"])
    current = read(tree, "age", current=True)
    tree.links.new(current.outputs["Value"], surface.node.inputs["Color"])

    def disable(scene, depsgraph=None):
        count.default_value = int(scene.frame_current != 3)

    bpy.app.handlers.frame_change_pre.append(disable)
    try:
        check_sequence(scene, [{0: (.25,) * 3}, {0: (.5,) * 3}, {}, {0: (.25,) * 3}])
    finally:
        bpy.app.handlers.frame_change_pre.remove(disable)


def test_vertex_to_smooth_instance():
    scene, material = base["make_scene"]()
    tree = material.node_tree
    mesh = next(o.data for o in scene.objects if o.type == "MESH")
    for face in mesh.polygons:
        face.use_smooth = True
    mesh.update()
    count, _, surface, _, bias = base["make_zone"](tree)
    count.default_value = 2
    vertex = tree.nodes.new("ShaderNodeVertexInfo").outputs["Vertex Index"]
    write(tree, "value", scale_add(tree, vertex, .125, .125), domain="VERTEX")
    source = read(tree, "value", current=True, index=3, domain="VERTEX")
    writer = state_node(tree, "Set", "value", "INSTANCE", "FLOAT")
    tree.links.new(count.node.outputs["Index"], writer.inputs["Zone"])
    tree.links.new(source.outputs["Value"], writer.inputs["Value"])
    local = read(tree, "value", current=True)
    tree.links.new(local.outputs["Value"], surface.node.inputs["Color"])
    tree.links.new(scale_add(tree, local.outputs["Value"], 2 * base["STEP"], bias.default_value), bias)
    check_sequence(scene, [{1: (.5,) * 3, 2: (.5,) * 3}])


if __name__ == "__main__":
    test_zone_history()
    test_current_dependency()
    test_zone_socket_and_bounds()
    test_empty_zone_reset()
    test_vertex_to_smooth_instance()
    print("EEVEE instance state: PASS", flush=True)
