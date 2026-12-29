# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check signed Geometry Curvature and deformation in a headless EEVEE render.

Run with --background --factory-startup --gpu-backend vulkan --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import tempfile

import bpy


SIZE = 96
ORTHO_SCALE = 8.0
PATCH_X = (-2.5, 0.0, 2.5)
CURVATURE_SCALE = 0.25
ZERO_BIAS = 0.5


def make_patch(scene, material, name, center_x, bend):
    # Counterclockwise faces point toward the camera. A negative bend makes a dome.
    side = 5
    coordinates = [0.4 * (i - 2) for i in range(side)]
    vertices = [(x, y, bend * (x * x + y * y)) for y in coordinates for x in coordinates]
    faces = [(i, i + 1, i + side + 1, i + side)
             for i in range(side * (side - 1)) if i % side != side - 1]
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(vertices, [], faces)
    mesh.update()
    for face in mesh.polygons:
        face.use_smooth = True
    mesh.materials.append(material)
    obj = bpy.data.objects.new(name, mesh)
    obj.location.x = center_x
    scene.collection.objects.link(obj)
    return obj


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 16
    scene.eevee.use_raytracing = False
    scene.render.resolution_x = scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'

    camera = bpy.data.cameras.new('Camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = ORTHO_SCALE
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.camera.location.z = 5.0
    scene.collection.objects.link(scene.camera)
    return scene


def make_material(socket_name):
    material = bpy.data.materials.new('Signed Curvature')
    tree = material.node_tree
    tree.nodes.clear()
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    curvature = geometry.outputs.get(socket_name)
    assert curvature is not None, f'Geometry node is missing the {socket_name} output'
    if socket_name == 'Geometric Curvature':
        assert curvature.identifier == 'Curvature', 'Saved socket identifier changed'
    assert curvature.type == 'VALUE', f'Curvature must be a float output, got {curvature.type}'

    # Bias the signed value into the positive emission range before reading linear EXR pixels.
    encode = tree.nodes.new('ShaderNodeMath')
    encode.operation = 'MULTIPLY_ADD'
    encode.inputs[1].default_value = CURVATURE_SCALE
    encode.inputs[2].default_value = ZERO_BIAS
    tree.links.new(curvature, encode.inputs[0])
    emission = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(encode.outputs[0], emission.inputs['Color'])
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    return material


def render_curvatures(scene, filepath):
    scene.render.filepath = str(filepath)
    bpy.ops.render.render(write_still=True)
    image = bpy.data.images.load(str(filepath), check_existing=False)
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        values = []
        for center_x in PATCH_X:
            x = int((0.5 + center_x / ORTHO_SCALE) * SIZE)
            offset = 4 * (SIZE // 2 * SIZE + x)
            rgba = tuple(image.pixels[offset:offset + 4])
            assert all(map(math.isfinite, rgba)) and rgba[3] > 0.99, (center_x, rgba)
            values.append((rgba[0] - ZERO_BIAS) / CURVATURE_SCALE)
        return values
    finally:
        bpy.data.images.remove(image)


def check_curvature(socket_name):
    scene = make_scene()
    material = make_material(socket_name)
    make_patch(scene, material, 'Convex', PATCH_X[0], -0.75)
    make_patch(scene, material, 'Concave', PATCH_X[1], 0.75)
    planar = make_patch(scene, material, 'Planar', PATCH_X[2], 0.0)
    planar.shape_key_add(name='Basis')
    deformation = planar.shape_key_add(name='Bowl')
    deformation.value = 0.0
    for point in deformation.data:
        x, y, _ = point.co
        point.co.z = 0.75 * (x * x + y * y)

    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'curvature.exr'
        before = render_curvatures(scene, filepath)
        print(f'Convex, concave, planar curvature: {before}', flush=True)
        assert before[0] > 0.01, f'Convex patch must have positive curvature: {before[0]}'
        assert before[1] < -0.01, f'Concave patch must have negative curvature: {before[1]}'
        assert abs(before[2]) < 0.005, f'Planar patch must have zero curvature: {before[2]}'

        # Change only evaluated vertex positions on the same object, mesh and material.
        deformation.value = 1.0
        after = render_curvatures(scene, filepath)
        print(f'Convex, concave, deformed curvature: {after}', flush=True)
        assert after[2] < -0.01, f'Deformed planar patch must have negative curvature: {after[2]}'


def check_node_types():
    retired = (
        'ShaderNodeVertexSample',
        'ShaderNodeVertexInterpolate',
        'ShaderNodeVertexCalculationInput',
        'ShaderNodeVertexCalculationOutput',
    )
    assert not any(hasattr(bpy.types, name) for name in retired), 'Retired vertex nodes are still registered'

    tree = bpy.data.node_groups.new('Instance Output registration', 'ShaderNodeTree')
    try:
        zone_input = tree.nodes.new('ShaderNodeInstanceOutputInput')
        zone_output = tree.nodes.new('ShaderNodeInstanceOutputOutput')
        assert zone_input.pair_with_output(zone_output), 'Instance Output pairing failed'
    finally:
        bpy.data.node_groups.remove(tree)


if __name__ == '__main__':
    for socket_name in ('Fragment Curvature', 'Geometric Curvature'):
        print(socket_name, flush=True)
        check_curvature(socket_name)
    check_node_types()
