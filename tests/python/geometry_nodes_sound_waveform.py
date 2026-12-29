# SPDX-License-Identifier: GPL-2.0-or-later

"""Integration tests for GeometryNodeSampleSoundWaveform."""

import math
import tempfile
import wave
from pathlib import Path

import bpy


SAMPLE_RATE = 48_000
PATTERN = (0.0, 0.5, -0.5, 0.0)


def write_test_sound(path):
    """Write a deterministic stereo PCM signal with an exact RMS window."""
    with wave.open(str(path), "wb") as sound:
        sound.setnchannels(2)
        sound.setsampwidth(2)
        sound.setframerate(SAMPLE_RATE)
        frames = []
        for value in PATTERN * (SAMPLE_RATE // len(PATTERN)):
            sample = int(value * 32767)
            frames.append(sample.to_bytes(2, "little", signed=True))
            frames.append((-sample).to_bytes(2, "little", signed=True))
        sound.writeframes(b"".join(frames))


def socket(node, name):
    assert node.inputs.get(name) is not None, f"missing input: {name}"
    return node.inputs[name]


def make_tree(sound, count, mode="WINDOW", all_channels=False, channel=0, height_only=False):
    tree = bpy.data.node_groups.new(f"Waveform {mode} {count}", "GeometryNodeTree")
    tree.interface.new_socket("Geometry", in_out="INPUT", socket_type="NodeSocketGeometry")
    tree.interface.new_socket("Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")

    group_output = tree.nodes.new("NodeGroupOutput")
    line = tree.nodes.new("GeometryNodeMeshLine")
    line.mode = "OFFSET"
    socket(line, "Count").default_value = count

    sample = tree.nodes.new("GeometryNodeSampleSoundWaveform")
    sample.name = "Waveform"
    sample.mode = mode
    sample.inputs["Sound"].default_value = sound
    socket(sample, "All Channels").default_value = all_channels
    socket(sample, "Channel").default_value = channel
    if mode == "WINDOW":
        socket(sample, "Count").default_value = count
    elif mode == "STEP":
        socket(sample, "Time Step").default_value = 1.0 / SAMPLE_RATE

    geometry = line.outputs["Mesh"]
    for name, output in (("wave_height", "Wave Height"),
                         ("wave_maximum", "Maximum"),
                         ("wave_minimum", "Minimum"),
                         ("wave_rms", "RMS")):
        store = tree.nodes.new("GeometryNodeStoreNamedAttribute")
        store.data_type = "FLOAT"
        store.domain = "POINT"
        socket(store, "Name").default_value = name
        tree.links.new(geometry, socket(store, "Geometry"))
        tree.links.new(sample.outputs[output], socket(store, "Value"))
        geometry = store.outputs["Geometry"]
        if height_only:
            break
    tree.links.new(geometry, group_output.inputs["Geometry"])
    return tree


def evaluate(tree, count):
    obj_data = bpy.data.meshes.new(tree.name + " mesh")
    obj = bpy.data.objects.new(tree.name, obj_data)
    bpy.context.scene.collection.objects.link(obj)
    modifier = obj.modifiers.new("Waveform", "NODES")
    modifier.node_group = tree
    depsgraph = bpy.context.evaluated_depsgraph_get()
    evaluated = obj.evaluated_get(depsgraph)
    mesh = evaluated.to_mesh()
    try:
        assert len(mesh.vertices) == count, (tree.name, len(mesh.vertices), count)
        result = {}
        for node in tree.nodes:
            if node.bl_idname != "GeometryNodeStoreNamedAttribute":
                continue
            name = node.inputs["Name"].default_value
            assert name in mesh.attributes, name
            result[name] = [item.value for item in mesh.attributes[name].data]
        return result
    finally:
        evaluated.to_mesh_clear()
        bpy.data.objects.remove(obj, do_unlink=True)
        bpy.data.meshes.remove(obj_data)
        bpy.data.node_groups.remove(tree)


def check_window_outputs(sound_path):
    sound = bpy.data.sounds.load(str(sound_path), check_existing=False)
    try:
        # 600 points divide 48 kHz into exact four-sample intervals over 50 ms.
        result = evaluate(make_tree(sound, 600), 600)
        assert all(abs(value) < 0.01 for value in result["wave_height"]), max(result["wave_height"])
        assert all(abs(value - 0.5) < 0.02 for value in result["wave_maximum"]), max(result["wave_maximum"])
        assert all(abs(value + 0.5) < 0.02 for value in result["wave_minimum"]), min(result["wave_minimum"])
        assert all(abs(value - math.sqrt(0.125)) < 0.02 for value in result["wave_rms"]), max(result["wave_rms"])
    finally:
        bpy.data.sounds.remove(sound)


def check_counts_and_modes(sound_path):
    sound = bpy.data.sounds.load(str(sound_path), check_existing=False)
    try:
        heights = {}
        for count in (1, 512, 1024, 1000):
            result = evaluate(make_tree(sound, count), count)
            heights[count] = result["wave_height"]
            # The 50 ms window contains 2400 frames. Use exact integer bin limits.
            for i in range(count):
                frame, remainder = divmod(2400 * i, count)
                first = frame + (remainder != 0)
                last = (2400 * (i + 1) + count - 1) // count
                values = [PATTERN[j % 4] for j in range(first, last)]
                a, b = PATTERN[frame % 4], PATTERN[(frame + 1) % 4]
                expected = {
                    "wave_height": a + (b - a) * remainder / count,
                    "wave_maximum": max(values),
                    "wave_minimum": min(values),
                    "wave_rms": math.sqrt(sum(x * x for x in values) / len(values)),
                }
                for name, value in expected.items():
                    assert abs(result[name][i] - value) < 0.0001, (count, i, name, result[name][i], value)
        assert heights[512] == heights[1024][::2]
        step = evaluate(make_tree(sound, 8195, mode="STEP"), 8195)
        for name, values in step.items():
            for i, actual in enumerate(values):
                value = PATTERN[i % 4]
                expected = abs(value) if name == "wave_rms" else value
                assert abs(actual - expected) < 0.0001, (name, i, actual, expected)
        single = evaluate(make_tree(sound, 8195, mode="STEP", height_only=True), 8195)
        assert single == {"wave_height": step["wave_height"]}
    finally:
        bpy.data.sounds.remove(sound)


def check_channels_interpolation_and_bounds(sound_path):
    sound = bpy.data.sounds.load(str(sound_path), check_existing=False)
    try:
        def set_time(tree, value):
            node = next(node for node in tree.nodes if node.bl_idname == "GeometryNodeSampleSoundWaveform")
            node.inputs["Time"].default_value = value

        mixed = evaluate(make_tree(sound, 4, mode="STEP", all_channels=True), 4)
        assert all(abs(value) < 0.01 for value in mixed["wave_height"])
        assert all(abs(value) < 0.01 for value in mixed["wave_maximum"])
        assert all(abs(value) < 0.01 for value in mixed["wave_minimum"])
        assert all(abs(value) < 0.01 for value in mixed["wave_rms"])

        right = evaluate(make_tree(sound, 4, mode="STEP", all_channels=False, channel=1), 4)
        expected = (0.0, -0.5, 0.5, 0.0)
        for actual, reference in zip(right["wave_height"], expected):
            assert abs(actual - reference) < 0.02, (actual, reference)

        half_sample = make_tree(sound, 1, mode="TIME", all_channels=False, channel=0)
        set_time(half_sample, 0.5 / SAMPLE_RATE)
        half = evaluate(half_sample, 1)
        assert abs(half["wave_height"][0] - 0.25) < 0.02, half["wave_height"][0]

        # Preserve an explicit TIME value just beyond an integer sample boundary.
        near_boundary = make_tree(sound, 1, mode="TIME", all_channels=False, channel=0)
        set_time(near_boundary, 0.1250000149011612)
        near_boundary.nodes["Waveform"].inputs["Duration"].default_value = 1.0 / SAMPLE_RATE
        result = evaluate(near_boundary, 1)
        assert abs(result["wave_height"][0] - 0.00035763) < 0.000001, result
        for name in ("wave_maximum", "wave_minimum", "wave_rms"):
            assert abs(result[name][0] - 0.5) < 0.0001, result

        before = make_tree(sound, 1, mode="TIME", all_channels=False, channel=0)
        set_time(before, -1.0)
        result = evaluate(before, 1)
        assert result["wave_height"] == [0.0]
        assert result["wave_maximum"] == [0.0]
        assert result["wave_minimum"] == [0.0]
        assert result["wave_rms"] == [0.0]
    finally:
        bpy.data.sounds.remove(sound)


def check_index_and_time_fields(sound_path):
    sound = bpy.data.sounds.load(str(sound_path), check_existing=False)
    try:
        tree = make_tree(sound, 6)
        sample = tree.nodes["Waveform"]
        sample.inputs["Count"].default_value = 4
        sample.inputs["Window Duration"].default_value = 4 / SAMPLE_RATE
        reverse = tree.nodes.new("FunctionNodeIntegerMath")
        reverse.operation = "SUBTRACT"
        reverse.inputs[0].default_value = 4
        index = tree.nodes.new("GeometryNodeInputIndex")
        tree.links.new(index.outputs[0], reverse.inputs[1])
        tree.links.new(reverse.outputs[0], sample.inputs["Index"])
        result = evaluate(tree, 6)
        for name, values in result.items():
            for actual, expected in zip(values, (0, 0, -0.5, 0.5, 0, 0)):
                assert abs(actual - (abs(expected) if name == "wave_rms" else expected)) < 0.0001, result

        tree = make_tree(sound, 8, mode="TIME")
        scale = tree.nodes.new("ShaderNodeMath")
        scale.operation = "MULTIPLY"
        scale.inputs[1].default_value = 1 / SAMPLE_RATE
        index = tree.nodes.new("GeometryNodeInputIndex")
        tree.links.new(index.outputs[0], scale.inputs[0])
        tree.links.new(scale.outputs[0], tree.nodes["Waveform"].inputs["Time"])
        result = evaluate(tree, 8)
        for i, value in enumerate(result["wave_height"]):
            assert abs(value - PATTERN[i % 4]) < 0.0001, result

        for method, expected in (("NEAREST", 0.5), ("LINEAR", 0.25), ("CUBIC", 0.3125)):
            tree = make_tree(sound, 1, mode="TIME")
            node = tree.nodes["Waveform"]
            node.interpolation = method
            node.inputs["Time"].default_value = 0.5 / SAMPLE_RATE
            result = evaluate(tree, 1)
            assert all(abs(v[0] - expected) < 0.0001 for v in result.values()), (method, result)

        for source, channel in ((None, 0), (sound, 2)):
            result = evaluate(make_tree(source, 8, channel=channel), 8)
            assert all(values == [0.0] * 8 for values in result.values()), result
    finally:
        bpy.data.sounds.remove(sound)


def check_pulses(directory):
    path = directory / "pulses.wav"
    pcm = bytearray(2 * 12290)
    pcm[8192:8194] = (16384).to_bytes(2, "little")
    pcm[-2:] = (-8192).to_bytes(2, "little", signed=True)
    with wave.open(str(path), "wb") as wav:
        wav.setparams((1, 2, SAMPLE_RATE, 0, "NONE", "not compressed"))
        wav.writeframes(pcm)
    sound = bpy.data.sounds.load(str(path), check_existing=False)
    try:
        tree = make_tree(sound, 2)
        tree.nodes["Waveform"].inputs["Window Duration"].default_value = 8192 / SAMPLE_RATE
        result = evaluate(tree, 2)
        assert result["wave_maximum"] == [0.0, 0.5], result
        assert result["wave_rms"] == [0.0, 0.5 / 64], result
        tree = make_tree(sound, 4, mode="STEP")
        tree.nodes["Waveform"].inputs["Start Time"].default_value = 12288 / SAMPLE_RATE
        result = evaluate(tree, 4)
        assert result["wave_height"] == [0.0, -0.25, 0.0, 0.0], result
        assert result["wave_rms"] == [0.0, 0.25, 0.0, 0.0], result
    finally:
        bpy.data.sounds.remove(sound)


def check_roundtrip(sound_path):
    sound = bpy.data.sounds.load(str(sound_path), check_existing=False)
    tree = make_tree(sound, 8, mode="STEP")
    tree.use_fake_user = True
    tree.nodes["Waveform"].interpolation = "CUBIC"
    name = tree.name
    filepath = str(sound_path.with_suffix(".blend"))
    bpy.ops.wm.save_as_mainfile(filepath=filepath, check_existing=False, relative_remap=False)
    bpy.ops.wm.open_mainfile(filepath=filepath, load_ui=False)
    tree = bpy.data.node_groups[name]
    node = tree.nodes["Waveform"]
    assert (node.mode, node.interpolation) == ("STEP", "CUBIC")
    reopened_sound = node.inputs["Sound"].default_value
    assert reopened_sound is not None
    try:
        result = evaluate(tree, 8)
        assert abs(result["wave_height"][2] + 0.5) < 0.0001, result
    finally:
        bpy.data.sounds.remove(reopened_sound)


def check_schema_and_existing_nodes():
    tree = bpy.data.node_groups.new("Schema", "GeometryNodeTree")
    try:
        waveform = tree.nodes.new("GeometryNodeSampleSoundWaveform")
        assert [socket.name for socket in waveform.outputs] == ["Wave Height", "Maximum", "Minimum", "RMS"]
        assert {item.identifier for item in waveform.bl_rna.properties["mode"].enum_items} >= {"WINDOW", "STEP", "TIME"}
        assert tree.nodes.new("GeometryNodeSampleSoundFrequencies")
        assert tree.nodes.new("GeometryNodeSoundInfo")
    finally:
        bpy.data.node_groups.remove(tree)


if __name__ == "__main__":
    check_schema_and_existing_nodes()
    # Windows readers may retain the WAV until Blender shuts down its audio cache.
    directory = Path(tempfile.mkdtemp(prefix="waveform-", dir=bpy.app.tempdir))
    path = directory / "waveform.wav"
    write_test_sound(path)
    check_window_outputs(path)
    check_counts_and_modes(path)
    check_channels_interpolation_and_bounds(path)
    check_index_and_time_fields(path)
    check_pulses(path.parent)
    check_roundtrip(path)
    print("Geometry node sound waveform tests passed", flush=True)
