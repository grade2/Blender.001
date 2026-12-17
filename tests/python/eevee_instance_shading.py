# SPDX-License-Identifier: GPL-2.0-or-later
"""EEVEE instance deformation and visibility, sampled in scene-linear EXR."""

import math
from pathlib import Path
import runpy
import tempfile

base = runpy.run_path(str(Path(__file__).with_name("eevee_instance_output.py")))


def sample(scene):
    with tempfile.TemporaryDirectory() as tmp:
        return base["render_samples"](scene, Path(tmp) / "sample.exr")[1]


def check(label, actual, expected):
    print(label, actual, "expected", expected, flush=True)
    return all(abs(a - b) < .015 for a, b in zip(actual, expected))


def tilted():
    scene, mat = base["make_scene"]()
    tree = mat.node_tree
    _, output, surface, _, _ = base["make_zone"](tree)
    add = output.inputs["Position"].links[0].from_node
    offset = add.inputs[1].links[0].from_node
    geo = add.inputs[0].links[0].from_node
    split = tree.nodes.new("ShaderNodeSeparateXYZ")
    tree.links.new(geo.outputs["Position"], split.inputs[0])
    # z = -x + constant; the unit normal must be (1, 0, 1) / sqrt(2).
    dz = base["scale_add"](tree, split.outputs[0], -1, base["SOURCE"][0] + .5)
    tree.links.new(dz, offset.inputs["Z"])
    tree.links.new(geo.outputs["Normal"], surface.node.inputs["Color"])
    c = math.sqrt(.5)
    return check("Tilted normal", sample(scene), (c, 0, c, 1))


def depth():
    scene, mat = base["make_scene"]()
    tree = mat.node_tree
    count, output, _, _, bias = base["make_zone"](tree)
    count.default_value = 2
    bias.node.inputs[1].default_value = 0
    offset = output.inputs["Position"].links[0].from_node.inputs[1].links[0].from_node
    dz = base["scale_add"](tree, count.node.outputs["Index"], -.5, .5)
    tree.links.new(dz, offset.inputs["Z"])
    first = check("Near layer first", sample(scene), (.15, .5, .55, 1))
    dz.node.inputs[1].default_value = .5
    last = check("Near layer last", sample(scene), (.4, .5, .55, 1))
    return first and last


def bent(smooth, sharp=False, rebuild=True):
    scene, mat = base["make_scene"]()
    mesh = next(o.data for o in scene.objects if o.type == "MESH")
    mesh.clear_geometry()
    mesh.from_pydata([(x, y, 0) for y in (-.5, .5) for x in (-.5, 0, .5)], [],
                     [(0, 1, 4, 3), (1, 2, 5, 4)])
    for poly in mesh.polygons:
        poly.use_smooth = smooth
    if sharp:
        next(e for e in mesh.edges if set(e.vertices) == {1, 4}).use_edge_sharp = True
    mesh.update()
    tree = mat.node_tree
    count, output, surface, _, _ = base["make_zone"](tree)
    output.use_smooth_normals = rebuild
    count.default_value = 2
    add = output.inputs["Position"].links[0].from_node
    offset = add.inputs[1].links[0].from_node
    geo = add.inputs[0].links[0].from_node
    split = tree.nodes.new("ShaderNodeSeparateXYZ")
    tree.links.new(geo.outputs["Position"], split.inputs[0])
    x = base["scale_add"](tree, split.outputs[0], 1, -base["SOURCE"][0])
    square = tree.nodes.new("ShaderNodeMath")
    square.operation = "MULTIPLY"
    tree.links.new(x, square.inputs[0])
    tree.links.new(x, square.inputs[1])
    slope = base["scale_add"](tree, count.node.outputs["Index"], -2, -2)
    z = tree.nodes.new("ShaderNodeMath")
    z.operation = "MULTIPLY"
    tree.links.new(square.outputs[0], z.inputs[0])
    tree.links.new(slope, z.inputs[1])
    tree.links.new(z.outputs[0], offset.inputs["Z"])
    tree.links.new(geo.outputs["Normal"], surface.node.inputs["Color"])
    # Probe the midpoint of the right face, 25% and 75% of the way across it.
    scene.render.resolution_x = scene.render.resolution_y = 240
    size = 240
    scene.eevee.taa_render_samples = 8
    with tempfile.TemporaryDirectory() as tmp:
        filepath = Path(tmp) / "ridge.exr"
        scene.render.filepath = str(filepath)
        bpy = base["bpy"]
        bpy.ops.render.render(write_still=True)
        image = bpy.data.images.load(str(filepath))
        ok = True
        try:
            for i in range(2):
                slope = i + 1
                for pixel in (4, 14):
                    x = round((base["PROBES"][i + 1][0] + 3) * size / 6) + pixel
                    y = round((base["FIRST_INSTANCE"][1] + 3) * size / 6)
                    start = 4 * (y * size + x)
                    actual = tuple(image.pixels[start:start + 4])
                    t = (pixel + .5) / 20 if smooth and rebuild and not sharp else 1
                    nx = t * slope / math.hypot(slope, 1)
                    nz = 1 - t + t / math.hypot(slope, 1)
                    mag = math.hypot(nx, nz)
                    ok &= check(f"Ridge smooth={smooth} sharp={sharp} layer={i}", actual,
                                (nx / mag, 0, nz / mag, 1))
        finally:
            bpy.data.images.remove(image)
    return ok


if __name__ == "__main__":
    assert all([tilted(), depth(), bent(False), bent(True, True), bent(True)]), "Instance shading failed"
    assert bent(True, rebuild=False), "Disabling smooth normals must preserve per-face deformation"
    print("Instance shading: PASS", flush=True)
