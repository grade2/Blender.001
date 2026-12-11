# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import tempfile
from pathlib import Path

import bpy

material = bpy.data.materials.new("Temporal")
material.use_nodes = True
nodes = material.node_tree.nodes
read = nodes.new("ShaderNodeReadFrameBuffer")
write = nodes.new("ShaderNodeSetFrameBuffer")
assert read.outputs.get("Value") is not None
assert read.inputs.get("Initial Value") is not None
assert write.inputs.get("Value") is not None
assert read.buffer_name == write.buffer_name

scene = bpy.context.scene
scene.render.engine = 'BLENDER_EEVEE'
scene.eevee.taa_render_samples = 4
scene.render.resolution_x = scene.render.resolution_y = 64
scene.render.resolution_percentage = 100
scene.render.image_settings.file_format = 'OPEN_EXR'
scene.frame_start, scene.frame_end = 1, 3
bpy.ops.object.select_all(action='SELECT')
bpy.ops.object.delete(use_global=False)
bpy.ops.object.camera_add(location=(0, 0, 4))
scene.camera = bpy.context.object
scene.camera.rotation_euler = (0, 0, 0)
scene.camera.data.type = 'ORTHO'
scene.camera.data.ortho_scale = 3.0
bpy.ops.mesh.primitive_plane_add(size=2)
bpy.context.object.data.materials.append(material)

links = material.node_tree.links
read.inputs['Initial Value'].default_value = 0.125
add = nodes.new('ShaderNodeMath')
add.operation = 'ADD'
add.inputs[1].default_value = 0.25
links.new(read.outputs['Value'], add.inputs[0])
links.new(add.outputs[0], write.inputs['Value'])
emission = nodes.new('ShaderNodeEmission')
links.new(read.outputs['Value'], emission.inputs['Color'])
output = next(node for node in nodes if node.type == 'OUTPUT_MATERIAL')
links.new(emission.outputs[0], output.inputs['Surface'])

failures = []


def check_sequence(expectations, step=1, label='feedback'):
    scene.frame_start, scene.frame_end = 1, max(expectations)
    scene.frame_step = step
    with tempfile.TemporaryDirectory() as tmp:
        scene.render.filepath = str(Path(tmp) / 'frame_')
        bpy.ops.render.render(animation=True)
        for frame, samples in expectations.items():
            image = bpy.data.images.load(str(Path(tmp) / f'frame_{frame:04}.exr'))
            try:
                actual = [image.pixels[(32 * 64 + x) * 4] for x, _, _ in samples]
                print(f'Material buffer {label} frame {frame}: {actual}')
                for measured, (x, low, high) in zip(actual, samples):
                    if not low <= measured <= high:
                        failures.append((label, frame, x, measured, (low, high)))
            finally:
                bpy.data.images.remove(image)


check_sequence({1: [(32, .12, .13)], 2: [(32, .37, .38)], 3: [(32, .62, .63)]})
check_sequence({1: [(32, .12, .13)], 3: [(32, .12, .13)]}, step=2)

# Evaluate the step at the four vertices: left vertices store 0, right vertices 1.
# The following frame interpolates those values linearly across the plane.
# Pixel centers x=15 and x=49 map to Generated X=0.11328125 and 0.91015625.
# Fragment capture/resampling instead gives approximately 0.30 and 0.70.
tex = nodes.new('ShaderNodeTexCoord')
separate = nodes.new('ShaderNodeSeparateXYZ')
threshold = nodes.new('ShaderNodeMath')
threshold.operation = 'GREATER_THAN'
threshold.inputs[1].default_value = 0.5
links.new(tex.outputs['Generated'], separate.inputs[0])
links.new(separate.outputs['X'], threshold.inputs[0])
links.new(threshold.outputs[0], write.inputs['Value'])
check_sequence({1: [(15, .12, .13), (49, .12, .13)],
                2: [(15, .10, .13), (49, .90, .92)]}, label='vertex step')

# Shared mesh and material must still keep separate history for each object.
left = next(obj for obj in scene.objects if obj.type == 'MESH')
left.scale = (0.45, 0.45, 0.45)
left.location.x = -0.72
right = left.copy()
scene.collection.objects.link(right)
right.location.x = 0.72
object_info = nodes.new('ShaderNodeObjectInfo')
links.new(object_info.outputs['Location'], separate.inputs[0])
threshold.inputs[1].default_value = 0.0
check_sequence({1: [(17, .12, .13), (47, .12, .13)],
                2: [(17, 0.0, .01), (47, .99, 1.01)]}, label='object isolation')

# Feedback must advance for every synced vertex, even without visible fragments.
# Keep both objects render-enabled and disable simplify culling; keyed transforms
# ensure the render depsgraph sees the movement before each frame is synced.
scene.render.use_simplify = False
links.new(add.outputs[0], write.inputs['Value'])
for obj in (left, right):
    obj.location.y = 8.0
    obj.keyframe_insert(data_path='location', frame=1)
    obj.location.y = 0.0
    obj.keyframe_insert(data_path='location', frame=2)
check_sequence({2: [(17, .37, .38), (47, .37, .38)]}, label='offscreen feedback')
for obj in (left, right):
    obj.animation_data_clear()
    obj.location.y = 0.0

# Also exclude a camera-independent implementation that still uses depth-tested
# fragments: an opaque cover hides both feedback objects only on the first frame.
cover_mesh = bpy.data.meshes.new('Feedback cover')
cover_mesh.from_pydata([(-2, -2, 0), (2, -2, 0), (2, 2, 0), (-2, 2, 0)],
                       [], [(0, 1, 2, 3)])
cover_mesh.update()
cover = bpy.data.objects.new('Feedback cover', cover_mesh)
scene.collection.objects.link(cover)
cover.location = (0.0, 0.0, 1.0)
cover.keyframe_insert(data_path='location', frame=1)
cover.location.y = 8.0
cover.keyframe_insert(data_path='location', frame=2)
check_sequence({2: [(17, .37, .38), (47, .37, .38)]}, label='occluded feedback')

assert not failures, failures
