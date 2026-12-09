# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE Vertex Calculation zones against independent per-vertex results.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import tempfile

import bpy
from mathutils import Vector
from mathutils.interpolate import poly_3d_calc


SIZE = 96
ORTHO_SCALE = 4.0
PROBES = ((37, 36), (57, 38), (48, 54))
POSITIONS = ((-1.4, -1.3, 0), (1.4, -1.3, 0), (0, 1.5, 0))
NORMALS = tuple(Vector(v).normalized() for v in ((1, 0.2, 0.15), (0.1, 1, 0.2), (0.25, 0.1, 1)))
TARGET = Vector((0.5, 0.5, 0.5))
ATTR_NAME = 'zone_test_weight'
ATTR_VALUES = (0.125, 0.5, 0.875)
CHANNELS = ('Noise', 'Attribute Squared', 'Normal Distance')
MATCH_TOLERANCE = 0.008
MIN_FRAGMENT_DIFFERENCE = 0.035


def add_gn_attribute(obj):
    modifier = obj.modifiers.new('Write a point attribute', 'NODES')
    tree = bpy.data.node_groups.new('Point attribute writer', 'GeometryNodeTree')
    modifier.node_group = tree
    for direction in ('INPUT', 'OUTPUT'):
        tree.interface.new_socket(name='Geometry', in_out=direction, socket_type='NodeSocketGeometry')
    group_input = tree.nodes.new('NodeGroupInput')
    group_output = tree.nodes.new('NodeGroupOutput')
    index = tree.nodes.new('GeometryNodeInputIndex')
    value = tree.nodes.new('ShaderNodeMath')
    value.operation = 'MULTIPLY_ADD'
    value.inputs[1].default_value = ATTR_VALUES[1] - ATTR_VALUES[0]
    value.inputs[2].default_value = ATTR_VALUES[0]
    tree.links.new(index.outputs['Index'], value.inputs[0])
    store = tree.nodes.new('GeometryNodeStoreNamedAttribute')
    store.data_type = 'FLOAT'
    store.domain = 'POINT'
    store.inputs['Name'].default_value = ATTR_NAME
    tree.links.new(value.outputs['Value'], store.inputs['Value'])
    tree.links.new(group_input.outputs['Geometry'], store.inputs['Geometry'])
    tree.links.new(store.outputs['Geometry'], group_output.inputs['Geometry'])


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
    scene.collection.objects.link(scene.camera)

    mesh = bpy.data.meshes.new('Smooth triangle')
    mesh.from_pydata(POSITIONS, [], [(0, 1, 2)])
    mesh.update()
    mesh.polygons[0].use_smooth = True
    mesh.normals_split_custom_set(NORMALS)
    obj = bpy.data.objects.new(mesh.name, mesh)
    obj.location.z = -4.0
    scene.collection.objects.link(obj)
    add_gn_attribute(obj)

    material = bpy.data.materials.new('Vertex Calculation test')
    tree = material.node_tree
    tree.nodes.clear()
    mesh.materials.append(material)
    emission = tree.nodes.new('ShaderNodeEmission')
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission.outputs[0], output.inputs['Surface'])
    return scene, tree, emission.inputs['Color']


def render_samples(scene, filepath):
    scene.render.filepath = str(filepath)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(filepath))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        samples = []
        for x, y in PROBES:
            offset = 4 * (y * SIZE + x)
            rgba = image.pixels[offset:offset + 4]
            assert rgba[3] > 0.99 and all(map(math.isfinite, rgba)), ((x, y), rgba)
            samples.append(rgba[:3])
        return samples
    finally:
        bpy.data.images.remove(image)


def combine_rgb(tree, outputs):
    combine = tree.nodes.new('ShaderNodeCombineColor')
    for name, socket in zip(('Red', 'Green', 'Blue'), outputs):
        tree.links.new(socket, combine.inputs[name])
    return combine.outputs['Color']


def noise_output(tree, w):
    noise = tree.nodes.new('ShaderNodeTexNoise')
    noise.noise_dimensions = '1D'
    noise.inputs['Scale'].default_value = 3.7
    noise.inputs['Detail'].default_value = 0.0
    tree.links.new(w, noise.inputs['W'])
    return noise.outputs['Fac']


def noise_at_vertices(scene, tree, color, filepath):
    # Use the stock fragment shader at constant inputs, not a vertex-stage helper.
    noise_samples = []
    for weight in ATTR_VALUES:
        constant = tree.nodes.new('ShaderNodeValue')
        constant.outputs['Value'].default_value = weight
        noise_samples.append(noise_output(tree, constant.outputs['Value']))
    tree.links.new(combine_rgb(tree, noise_samples), color)
    return render_samples(scene, filepath)[0]


def case_outputs(tree, weight, normal):
    squared = tree.nodes.new('ShaderNodeMath')
    squared.operation = 'MULTIPLY'
    tree.links.new(weight, squared.inputs[0])
    tree.links.new(weight, squared.inputs[1])
    distance = tree.nodes.new('ShaderNodeVectorMath')
    distance.operation = 'DISTANCE'
    distance.inputs[1].default_value = TARGET
    tree.links.new(normal, distance.inputs[0])
    return noise_output(tree, weight), squared.outputs['Value'], distance.outputs['Value']


def expected_samples(noise):
    values = (noise, tuple(v * v for v in ATTR_VALUES), tuple((n - TARGET).length for n in NORMALS))
    samples = []
    for x, y in PROBES:
        # The triangle faces the orthographic camera, so pixel centers
        # map directly into the original triangle's XY coordinates.
        xy = tuple(((p + 0.5) / SIZE - 0.5) * ORTHO_SCALE for p in (x, y))
        barycentric = poly_3d_calc(POSITIONS, (*xy, 0.0))
        assert min(barycentric) > 0.1, ((x, y), barycentric)
        samples.append(tuple(sum(w * v for w, v in zip(barycentric, channel)) for channel in values))
    return samples


def assert_matches(actual, expected, label):
    for probe, rgb, reference in zip(PROBES, actual, expected):
        for name, value, target in zip(CHANNELS, rgb, reference):
            assert abs(value - target) < MATCH_TOLERANCE, (label, name, probe, value, target)


def check_supported(scene, tree, color, filepath, zone_input, zone_output):
    expected = expected_samples(noise_at_vertices(scene, tree, color, filepath))

    attribute = tree.nodes.new('ShaderNodeAttribute')
    attribute.attribute_name = ATTR_NAME
    weight = attribute.outputs['Factor']
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    tree.links.new(combine_rgb(tree, case_outputs(tree, weight, geometry.outputs['Normal'])), color)
    fragment = render_samples(scene, filepath)
    for index, label in enumerate(CHANNELS):
        error = max(abs(rgb[index] - ref[index]) for rgb, ref in zip(fragment, expected))
        assert error > MIN_FRAGMENT_DIFFERENCE, ('fragment control', label, error, fragment, expected)

    sample = tree.nodes.new('ShaderNodeVertexSample')
    tree.links.new(weight, zone_input.inputs['Weight'])
    tree.links.new(sample.outputs['Shading Normal'], zone_input.inputs['Normal'])
    vertex_outputs = case_outputs(tree, zone_input.outputs['Weight'], zone_input.outputs['Normal'])
    for name, socket in zip(CHANNELS, vertex_outputs):
        tree.links.new(socket, zone_output.inputs[name])
    tree.links.new(combine_rgb(tree, [zone_output.outputs[name] for name in CHANNELS]), color)
    actual = render_samples(scene, filepath)
    print(f'Vertex Calculation: {actual}; reference {expected}; fragment control {fragment}', flush=True)
    assert_matches(actual, expected, 'vertex zone')


def check_unsupported(scene, tree, color, filepath, zone_input, zone_output):
    # Image Texture is valid in a fragment shader, but unsupported in a vertex region.
    image = bpy.data.images.new('Nonzero texel', 1, 1, float_buffer=True)
    image.pixels[:] = (0.65, 0.65, 0.65, 1.0)
    image.update()
    texture = tree.nodes.new('ShaderNodeTexImage')
    texture.image = image
    texture.interpolation = 'Closest'

    tree.links.new(texture.outputs['Color'], color)
    fragment = render_samples(scene, filepath)
    assert all(min(rgb) > 0.5 for rgb in fragment), ('unsupported fragment control', fragment)
    tree.links.new(zone_input.outputs['Normal'], texture.inputs['Vector'])
    tree.links.new(texture.outputs['Color'], zone_output.inputs[CHANNELS[0]])
    tree.links.new(zone_output.outputs[CHANNELS[0]], color)
    actual = render_samples(scene, filepath)
    assert all(max(map(abs, rgb)) < MATCH_TOLERANCE for rgb in actual), ('unsupported output', actual)
    print(f'Unsupported Image Texture: zone {actual}; fragment {fragment}')


def main():
    scene, tree, color = make_scene()
    for name in ('ShaderNodeVertexCalculationInput', 'ShaderNodeVertexCalculationOutput'):
        assert hasattr(bpy.types, name), f'{name} is not registered'
    zone_input = tree.nodes.new('ShaderNodeVertexCalculationInput')
    zone_output = tree.nodes.new('ShaderNodeVertexCalculationOutput')
    zone_input.pair_with_output(zone_output)
    zone_output.zone_items.new('FLOAT', 'Weight')
    zone_output.zone_items.new('VECTOR', 'Normal')
    for name in CHANNELS:
        zone_output.zone_items.new('FLOAT', name)

    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'vertex_calculation_zone.exr'
        check_supported(scene, tree, color, filepath, zone_input, zone_output)
        check_unsupported(scene, tree, color, filepath, zone_input, zone_output)


if __name__ == '__main__':
    main()
