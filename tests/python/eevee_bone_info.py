# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE Bone Info: run with blender -b --factory-startup --python-exit-code 1 -P this_file.py."""

import math
import runpy
import tempfile
from pathlib import Path

import bpy
from mathutils import Vector


RenderCase = runpy.run_path(str(Path(__file__).with_name('eevee_material_frame_buffer_indexed.py')))['RenderCase']
BONE = 'Control.\u9aa8'
OUTPUTS = ('Head', 'Tail', 'X Axis', 'Y Axis', 'Z Axis', 'Rotation', 'Scale', 'Exists',
           'Pose X', 'Pose Y', 'Pose Z', 'Rest X', 'Rest Y', 'Rest Z', 'Rest Head')


def make_rig(x):
    bpy.ops.object.armature_add(enter_editmode=True, location=(x, .25, .125))
    rig = bpy.context.object
    bone = rig.data.edit_bones[0]
    bone.name = BONE
    bone.use_deform = False
    bone.head = (.125, .25, 0)
    bone.tail = (.25, .875, .25)
    bone.roll = .15
    bpy.ops.object.mode_set(mode='OBJECT')
    rig.rotation_euler.z = x
    pose = rig.pose.bones[BONE]
    pose.rotation_mode = 'XYZ'
    pose.scale = (.75, 1.25, .5)
    for frame in (1, 2):
        pose.location.x = frame * .125
        pose.rotation_euler = (.1, -.2, frame * .25)
        pose.keyframe_insert('location', frame=frame)
        pose.keyframe_insert('rotation_euler', frame=frame)
    return rig


def test_binding_persistence():
    tree = bpy.data.node_groups.new("Pose Binding", "ShaderNodeTree")
    tree.use_fake_user = True
    node = tree.nodes.new("ShaderNodeBoneInfo")
    node.bone_name = BONE
    node.space = "OBJECT"
    rig = make_rig(0.0)
    count = rig.users
    node.armature = rig
    node.armature = rig
    assert node.armature == rig and rig.users == count + 1
    node.armature = bpy.data.objects["Cube"]
    assert node.armature == rig
    other = tree.copy()
    assert other.nodes[node.name].armature == rig and rig.users == count + 2
    bpy.data.node_groups.remove(other)
    node.armature = None
    assert node.armature is None and rig.users == count
    node.armature = rig
    rig_name, tree_name, node_name = rig.name, tree.name, node.name
    with tempfile.TemporaryDirectory() as directory:
        path = str(Path(directory) / "binding.blend")
        bpy.ops.wm.save_as_mainfile(filepath=path, copy=True)
        bpy.ops.wm.open_mainfile(filepath=path, load_ui=False)
        loaded = bpy.data.node_groups[tree_name].nodes[node_name]
        assert loaded.armature == bpy.data.objects[rig_name]
        assert loaded.bone_name == BONE and loaded.space == "OBJECT"


def shader_rows(case, override):
    def info(name=BONE):
        node = case.nodes.new('ShaderNodeBoneInfo')
        assert node.armature is None and node.space == 'WORLD'
        node.bone_name = name
        assert node.bone_name == name
        return node

    auto = info()
    rows = {}
    for name in OUTPUTS:
        assert auto.outputs[name].type == ('VALUE' if name == 'Exists' else 'VECTOR'), name
        rows[name] = auto.outputs[name]
    for space in ('OBJECT', 'ARMATURE'):
        local = info()
        local.space = space
        rows[space] = local.outputs['Head']
    explicit = info()
    explicit.armature = override
    rows['Override'] = explicit.outputs['Head']
    missing = info('Missing')
    rows.update(('Missing ' + name, missing.outputs[name]) for name in OUTPUTS)

    # Write a distinct value per vertex, then fetch vertex 2 from this same frame.
    index = case.nodes.new('ShaderNodeVertexInfo').outputs['Vertex Index']
    offset = case.combine(case.math('MULTIPLY', index, .125), 0, 0)
    case.write('pose', case.vector_add(rows['Head'], offset), 'VECTOR')
    read = case.read('pose', (0, 0, 0), 'VECTOR', index=2)
    read.frame_source = 'CURRENT'
    rows['Vertex'] = read.outputs['Vector']

    # One horizontal band per result. Bias signed vectors before emission.
    y = case.separate(case.nodes.new('ShaderNodeTexCoord').outputs['Generated'])['Y']
    result = rows['Head']
    for i, value in enumerate(list(rows.values())[1:], 1):
        mix = case.nodes.new('ShaderNodeMix')
        mix.data_type = 'VECTOR'
        case.connect(case.math('GREATER_THAN', y, i / len(rows)), mix.inputs[0])
        case.connect(result, mix.inputs[4])
        case.connect(value, mix.inputs[5])
        result = mix.outputs[1]
    case.display(case.vector_add(result, (2, 2, 2)))
    return list(rows)


def expected_rows(obj, rig, override):
    bone = rig.pose.bones[BONE]
    pose = rig.matrix_world @ bone.matrix
    rest = rig.matrix_world @ bone.bone.matrix_local
    values = {
        'Head': pose.translation,
        'Tail': rig.matrix_world @ bone.tail,
        'Rest Head': rest.translation,
        'Rotation': pose.to_euler('XYZ'),
        'Scale': pose.to_scale(),
        'Exists': (1, 1, 1),
        'ARMATURE': bone.head,
        'OBJECT': obj.matrix_world.inverted() @ pose.translation,
        'Override': override.matrix_world @ override.pose.bones[BONE].head,
        'Vertex': pose.translation + Vector((.25, 0, 0)),
    }
    for i, axis in enumerate('XYZ'):
        values['Pose ' + axis] = pose.col[i].xyz
        values[axis + ' Axis'] = pose.col[i].xyz.normalized()
        values['Rest ' + axis] = rest.col[i].xyz
    values.update(('Missing ' + name, (0, 0, 0)) for name in OUTPUTS)
    return values


def test_bone_info():
    case = RenderCase('Bone Info', [(-.5, -1, 0), (.5, -1, 0), (.5, 1, 0), (-.5, 1, 0)])
    scene = case.scene
    left = case.obj
    right = left.copy()
    scene.collection.objects.link(right)
    left.location.x, right.location.x = -.75, .75
    left.scale = right.scale = (1.5, 1.5, 1.5)
    a, b, override = make_rig(-.5), make_rig(.5), make_rig(.125)
    left.modifiers.new('Rig', 'ARMATURE').object = a
    bpy.context.view_layer.update()
    right.parent = b
    right.matrix_parent_inverse = b.matrix_world.inverted()

    rows = shader_rows(case, override)
    size = 8 * len(rows)
    scene.render.resolution_x = scene.render.resolution_y = size
    scene.eevee.taa_render_samples = 1
    scene.frame_start, scene.frame_end = 1, 2
    with tempfile.TemporaryDirectory() as directory:
        scene.render.filepath = str(Path(directory) / 'bone_')
        bpy.ops.render.render(animation=True)
        for frame in (1, 2):
            scene.frame_set(frame)
            graph = bpy.context.evaluated_depsgraph_get()
            image = bpy.data.images.load(str(Path(directory) / f'bone_{frame:04}.exr'))
            try:
                pixels = image.pixels[:]
            finally:
                bpy.data.images.remove(image)
            for x, obj, rig in ((size // 4, left, a), (3 * size // 4, right, b)):
                expected = expected_rows(obj.evaluated_get(graph), rig.evaluated_get(graph),
                                         override.evaluated_get(graph))
                for i, name in enumerate(rows):
                    start = 4 * ((8 * i + 4) * size + x)
                    rgb = tuple(c - 2 for c in pixels[start:start + 3])
                    assert all(math.isfinite(v) and abs(v - e) < .008 for v, e in zip(rgb, expected[name])), (
                        frame, obj.name, name, rgb, tuple(expected[name]))


if __name__ == '__main__':
    test_binding_persistence()
    test_bone_info()
    print('Bone Info numerical tests: PASS', flush=True)
