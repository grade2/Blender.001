# SPDX-FileCopyrightText: 2026 Blender Authors

# SPDX-License-Identifier: GPL-2.0-or-later

import runpy
import struct
import tempfile
import zlib
from itertools import product
from pathlib import Path

import bpy


def voxel(x, y, z):
    return (32 + 160 * x, 48 + 160 * y, 64 + 160 * z, 96 + 32 * z)


def fixtures(root):
    # Native formats and PNG store the top scanline first.
    layers = [bytes(c for y in (1, 0) for x in (0, 1) for c in voxel(x, y, z)) for z in (0, 1)]
    data = b"".join(layers)
    header = [124, 0x80100F, 2, 2, 8, 2, 1] + [0] * 11
    header += [32, 0x41, 0, 32, 255, 0xFF00, 0xFF0000, 0xFF000000, 0x1008, 0x200000, 0, 0, 0]
    dds = b"DDS " + struct.pack("<31I", *header) + data
    (root / "volume.dds").write_bytes(dds)
    (root / "short.dds").write_bytes(dds[:-1])
    magic = bytes.fromhex("AB 4B 54 58 20 32 30 BB 0D 0A 1A 0A")
    dfd = struct.pack("<IIHH4B4B8B", 92, 0, 2, 88, 1, 1, 1, 0, 0, 0, 0, 0, 4, *([0] * 7))
    for i, channel in enumerate((0, 1, 2, 15)):
        dfd += struct.pack("<HBBIII", 8 * i, 7, channel, 0, 0, 255)
    for name, scheme, payload in (("raw", 0, data), ("packed", 3, zlib.compress(data))):
        header = struct.pack("<13I2Q", 37, 1, 2, 2, 2, 0, 1, 1, scheme, 104, len(dfd), 0, 0, 0, 0)
        level = struct.pack("<3Q", 104 + len(dfd), len(payload), len(data))
        (root / (name + ".ktx2")).write_bytes(magic + header + level + dfd + payload)

    def chunk(kind, raw):
        return struct.pack(">I", len(raw)) + kind + raw + struct.pack(">I", zlib.crc32(kind + raw))

    def png(name, pixels):
        ihdr = struct.pack(">2I5B", 2, len(pixels) // 8, 8, 6, 0, 0, 0)
        rows = b"".join(bytes(1) + pixels[i:i + 8] for i in range(0, len(pixels), 8))
        (root / name).write_bytes(bytes.fromhex("89504E470D0A1A0A") + chunk(b"IHDR", ihdr) +
                                  chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

    png("atlas.png", data)
    scene = bpy.context.scene
    scene.render.image_settings.file_format = "OPEN_EXR"
    scene.render.image_settings.color_depth = "32"
    for z, layer in enumerate(layers):
        png(f"slice{z + 7:03}.png", layer)
        image = bpy.data.images.new("Slice", width=2, height=2, alpha=True, float_buffer=True)
        image.pixels[:] = [c / 255 for y in (0, 1) for x in (0, 1) for c in (*voxel(x, y, z)[:3], 255)]
        image.save_render(str(root / f"slice{z + 7:03}.exr"), scene=scene)
        bpy.data.images.remove(image)

    import openvdb
    vector, scalar = openvdb.Vec3SGrid(), openvdb.FloatGrid()
    vector.name, scalar.name = "velocity", "density"
    for x, y, z in product(range(2), repeat=3):
        ijk = (x - 10, y + 7, z - 4)
        vector.getAccessor().setValueOn(ijk, tuple(c / 255 for c in voxel(x, y, z)[:3]))
        scalar.getAccessor().setValueOn(ijk, voxel(x, y, z)[2] / 255)
    openvdb.write(str(root / "volume.vdb"), grids=[scalar, vector])


def test_storage(directory):
    material = bpy.data.materials.new("Texture3DTest")
    material.use_fake_user = True
    material.use_nodes = True
    node = material.node_tree.nodes.new("ShaderNodeTexImage3D")
    node.name = "VolumeTest"
    assert node.inputs["Vector"].type == "VECTOR"
    assert node.outputs["Color"].type == "RGBA"
    assert node.outputs["Alpha"].type == "VALUE"
    fields = dict(source="ATLAS", filepath="//tiles.png", columns=3, rows=2,
                  interpolation="Closest", extension="CLIP", grid_name="temperature", slices=6)
    for key, value in fields.items():
        setattr(node, key, value)
    path = str(directory / "roundtrip.blend")
    bpy.ops.wm.save_as_mainfile(filepath=path, relative_remap=False)
    bpy.ops.wm.open_mainfile(filepath=path)
    node = bpy.data.materials["Texture3DTest"].node_tree.nodes["VolumeTest"]
    for key, value in fields.items():
        assert getattr(node, key) == value, key


def test_sampling():
    render_case = runpy.run_path(str(Path(__file__).with_name("eevee_material_frame_buffer_indexed.py")))["RenderCase"]
    position = (.25, .75, .75)
    rgb = tuple(c / 255 for c in voxel(0, 1, 1)[:3])

    def make_node(case, filename, source="FILE", co=position, **settings):
        node = case.nodes.new("ShaderNodeTexImage3D")
        node.filepath = "//" + filename
        node.source = source
        node.interpolation = "Closest"
        node.extension = "EXTEND"
        node.inputs["Vector"].default_value = co
        for field, value in settings.items():
            setattr(node, field, value)
        return node.outputs

    def check(name, expected=rgb, **settings):
        case = render_case(name + str(settings))
        case.display(make_node(case, name, **settings)["Color"])
        case.sequence({1: expected})

    check("volume.dds")
    check("raw.ktx2")
    check("packed.ktx2")
    check("atlas.png", source="ATLAS", rows=2)
    for ext in ("png", "exr"):
        check("slice007." + ext, source="SEQUENCE", slices=2)
    check("volume.vdb", source="VDB", grid_name="velocity")
    check("volume.vdb", (rgb[2],) * 3, source="VDB", grid_name="density")
    check("volume.dds", (112 / 255, 128 / 255, 144 / 255), co=(.5, .5, .5), interpolation="Linear")
    check("volume.dds", rgb, co=(1.25, -.25, 1.75), extension="REPEAT")
    check("volume.dds", rgb, co=(-.25, 1.25, 1.75), extension="EXTEND")
    check("volume.dds", (0, 0, 0), co=(.25, .75, 1.75), extension="CLIP")
    check("short.dds", (1, 0, 1))

    case = render_case("distinct and repeated 3D samplers")
    a = make_node(case, "volume.dds")
    b = make_node(case, "atlas.png", "ATLAS", (.75, .25, .25), rows=2)
    c = make_node(case, "volume.dds", co=(.75, .75, .25))
    case.display(case.combine(a["Alpha"], b["Alpha"], case.separate(c["Color"])["X"]))
    case.sequence({1: (128 / 255, 96 / 255, 192 / 255)})

    case = render_case("vertex field texture fetch")
    sample = make_node(case, "volume.dds")
    case.write("voxel", sample["Color"], "VECTOR")
    read = case.read("voxel", (0, 0, 0), "VECTOR", index=0)
    read.frame_source = "CURRENT"
    case.display(read.outputs["Vector"])
    case.sequence({1: rgb, 2: rgb, 3: rgb})


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        test_storage(Path(tmp))
        fixtures(Path(tmp))
        test_sampling()
        print("EEVEE 3D texture tests passed")
