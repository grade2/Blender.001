# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE Vertex Interpolate and Vertex Sample against precomputed point attributes.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

import math
from pathlib import Path
import tempfile

import bpy
from mathutils import Vector


SIZE = 96
PROBES = ((35, 34), (48, 39), (60, 39))
MATCH_TOLERANCE = 0.005
MIN_FRAGMENT_DIFFERENCE = 0.04


def check_sockets(node, **extra_outputs):
    sockets = {'Value': 'VALUE', 'Vector': 'VECTOR'}
    for side, collection, expected in (('input', node.inputs, sockets),
                                       ('output', node.outputs, sockets | extra_outputs)):
        assert len(collection) == len(expected) and {socket.name: socket.type for socket in collection} == expected, (
            node.bl_idname, side, [(socket.name, socket.type) for socket in collection])
        for socket in collection:
            assert socket.enabled and not socket.hide, f'{side} {socket.name} is not visible'


def attribute_output(tree, name, output):
    node = tree.nodes.new('ShaderNodeAttribute')
    node.attribute_name = name
    return node.outputs[output]


def render_samples(scene, filepath, probes=PROBES):
    scene.render.filepath = str(filepath)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(filepath))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        samples = []
        for x, y in probes:
            offset = 4 * (y * SIZE + x)
            rgba = image.pixels[offset:offset + 4]
            assert rgba[3] > 0.99 and all(map(math.isfinite, rgba)), ((x, y), rgba)
            samples.append(rgba[:3])
        return samples
    finally:
        bpy.data.images.remove(image)


def check_interpolation(scene, mesh, interpolate, sample, emission, filepath, socket, values):
    is_vector = socket == 'Vector'
    data_type, data_field = ('FLOAT_VECTOR', 'vector') if is_vector else ('FLOAT', 'value')
    input_name = 'interpolate_input'
    squared_name = 'interpolate_squared'
    input_attr = mesh.attributes.new(input_name, data_type, 'POINT')
    for element, value in zip(input_attr.data, values):
        setattr(element, data_field, value)
    squared_attr = mesh.attributes.new(squared_name, data_type, 'POINT')
    for element, value in zip(squared_attr.data, values):
        squared = tuple(v * v for v in value) if is_vector else value * value
        setattr(element, data_field, squared)
    mesh.update()

    tree = interpolate.id_data
    output_name = 'Vector' if is_vector else 'Factor'
    raw = attribute_output(tree, input_name, output_name)
    precomputed = attribute_output(tree, squared_name, output_name)
    multiply = tree.nodes.new('ShaderNodeVectorMath' if is_vector else 'ShaderNodeMath')
    multiply.operation = 'MULTIPLY'
    tree.links.new(raw, multiply.inputs[0])
    tree.links.new(raw, multiply.inputs[1])
    expression = multiply.outputs['Vector' if is_vector else 'Value']
    tree.links.new(expression, interpolate.inputs[socket])

    samples = {}
    for label, output in (('precomputed', precomputed), ('fragment', expression),
                          ('vertex', interpolate.outputs[socket])):
        tree.links.new(output, emission.inputs['Color'])
        samples[label] = render_samples(scene, filepath)

    for probe, expected, fragment, actual in zip(PROBES, samples['precomputed'],
                                                  samples['fragment'], samples['vertex']):
        fragment_error = max(abs(a - b) for a, b in zip(expected, fragment))
        assert fragment_error > MIN_FRAGMENT_DIFFERENCE, (socket, probe, expected, fragment)
        vertex_error = max(abs(a - b) for a, b in zip(expected, actual))
        assert vertex_error < MATCH_TOLERANCE, (socket, probe, expected, actual, fragment)

    # Move the same multiply across the Sample-to-Interpolate boundary.
    tree.links.new(expression, sample.inputs[socket])
    tree.links.new(sample.outputs[socket], interpolate.inputs[socket])
    tree.links.new(interpolate.outputs[socket], emission.inputs['Color'])
    before_boundary = render_samples(scene, filepath)
    tree.links.new(raw, sample.inputs[socket])
    tree.links.new(interpolate.outputs[socket], multiply.inputs[0])
    tree.links.new(interpolate.outputs[socket], multiply.inputs[1])
    tree.links.new(expression, emission.inputs['Color'])
    after_boundary = render_samples(scene, filepath)
    for label, expected_samples, actual_samples in (
            ('before boundary', samples['precomputed'], before_boundary),
            ('after boundary', samples['fragment'], after_boundary)):
        for probe, expected, actual in zip(PROBES, expected_samples, actual_samples):
            assert max(abs(a - b) for a, b in zip(expected, actual)) < MATCH_TOLERANCE, (
                'Vertex Sample', socket, label, probe, expected, actual)
    tree.links.new(raw, multiply.inputs[0])
    tree.links.new(raw, multiply.inputs[1])

    if is_vector:
        # Separate XYZ is not in the initial vertex-stage allowlist. Its upstream
        # multiply must stay fragment-side instead of being partially hoisted.
        separate = tree.nodes.new('ShaderNodeSeparateXYZ')
        tree.links.new(expression, separate.inputs['Vector'])
        combine = tree.nodes.new('ShaderNodeCombineXYZ')
        for axis in 'XYZ':
            tree.links.new(separate.outputs[axis], combine.inputs[axis])
        tree.links.new(combine.outputs['Vector'], interpolate.inputs[socket])
        tree.links.new(interpolate.outputs[socket], emission.inputs['Color'])
        fallback = render_samples(scene, filepath)
        for expected, actual in zip(samples['fragment'], fallback):
            assert max(abs(a - b) for a, b in zip(expected, actual)) < MATCH_TOLERANCE, (expected, actual)
        tree.links.new(combine.outputs['Vector'], sample.inputs[socket])
        tree.links.new(sample.outputs[socket], interpolate.inputs[socket])
        unsupported = render_samples(scene, filepath)
        for probe, actual in zip(PROBES, unsupported):
            assert max(map(abs, actual)) < MATCH_TOLERANCE, ('unsupported Vertex Sample', socket, probe, actual)
        tree.nodes.remove(combine)
        tree.nodes.remove(separate)
    print(f'{socket}: {samples}, Sample before {before_boundary}, Sample after {after_boundary}')
    mesh.attributes.remove(mesh.attributes[input_name])
    mesh.attributes.remove(mesh.attributes[squared_name])
    for node in (raw.node, precomputed.node, multiply):
        tree.nodes.remove(node)


def check_vertex_sample(scene, mesh, interpolate, sample, emission, filepath):
    tree = interpolate.id_data

    # A smooth triangle with three distinct custom corner normals. Its geometric
    # normal comes from the winding, not the authored shading normals.
    shading_normals = tuple(Vector(v).normalized() for v in ((1, 0.2, 0.15), (0.1, 1, 0.2), (0.25, 0.1, 1)))
    mesh.polygons[0].use_smooth = True
    mesh.normals_split_custom_set(shading_normals)
    p0, p1, p2 = (vertex.co for vertex in mesh.vertices)
    geometric_normal = (p1 - p0).cross(p2 - p0).normalized()
    target = Vector((0.5, 0.5, 0.5))

    normal_attr = mesh.attributes.new('expected_normal', 'FLOAT_VECTOR', 'POINT')
    distance_attr = mesh.attributes.new('expected_distance', 'FLOAT', 'POINT')
    expected_normal = attribute_output(tree, normal_attr.name, 'Vector')
    expected_distance = attribute_output(tree, distance_attr.name, 'Factor')
    distance = tree.nodes.new('ShaderNodeVectorMath')
    distance.operation = 'DISTANCE'
    distance.inputs[1].default_value = target
    tree.links.new(distance.outputs['Value'], interpolate.inputs['Value'])

    for socket, normals in (('Shading Normal', shading_normals), ('Geometric Normal', (geometric_normal,) * 3)):
        for i, normal in enumerate(normals):
            normal_attr.data[i].vector = normal
            distance_attr.data[i].value = (normal - target).length
        mesh.update()
        normal_output = sample.outputs[socket]
        tree.links.new(normal_output, interpolate.inputs['Vector'])
        tree.links.new(normal_output, distance.inputs[0])
        for label, expected_output, actual_output in (
                ('normal', expected_normal, interpolate.outputs['Vector']),
                ('distance', expected_distance, interpolate.outputs['Value'])):
            tree.links.new(expected_output, emission.inputs['Color'])
            expected_samples = render_samples(scene, filepath)
            tree.links.new(actual_output, emission.inputs['Color'])
            actual_samples = render_samples(scene, filepath)
            for probe, expected, actual in zip(PROBES, expected_samples, actual_samples):
                assert max(abs(a - b) for a, b in zip(expected, actual)) < MATCH_TOLERANCE, (
                    socket, label, probe, expected, actual)
            if socket == 'Shading Normal' and label == 'distance':
                # Native fragment shading is a negative control: distance after
                # interpolation must not look like interpolated vertex distances.
                geometry = tree.nodes.new('ShaderNodeNewGeometry')
                tree.links.new(geometry.outputs['Normal'], distance.inputs[0])
                tree.links.new(distance.outputs['Value'], emission.inputs['Color'])
                fragment_samples = render_samples(scene, filepath)
                for probe, expected, fragment in zip(PROBES, expected_samples, fragment_samples):
                    assert max(abs(a - b) for a, b in zip(expected, fragment)) > MIN_FRAGMENT_DIFFERENCE, (
                        socket, label, probe, expected, fragment)
                tree.nodes.remove(geometry)
            print(f'{socket} {label}: expected {expected_samples}, vertex {actual_samples}')


def check_folded_geometric_normal(scene, obj, interpolate, normal_output, emission, filepath):
    # The two raster triangles of one non-planar quad have different normals.
    mesh = bpy.data.meshes.new('Folded quad')
    mesh.from_pydata([(-1.4, -1.4, -4), (2.1, -2.1, -6), (1.4, 1.4, -4), (-2.1, 2.1, -6)], [], [(0, 1, 2, 3)])
    mesh.materials.append(obj.data.materials[0])
    obj.data = mesh

    mesh.calc_loop_triangles()
    probes = []
    normals = []
    for triangle in mesh.loop_triangles:
        points = [mesh.vertices[index].co for index in triangle.vertices]
        p0, p1, p2 = points
        normals.append((p1 - p0).cross(p2 - p0).normalized())
        # Probe the centroid in screen space, far from the shared edge.
        probes.append(tuple(int(SIZE * (0.5 + sum(p[axis] / -p.z for p in points) / 3)) for axis in (0, 1)))
    assert len(normals) == 2 and (normals[0] - normals[1]).length > 0.1, normals

    tree = interpolate.id_data
    tree.links.new(normal_output, interpolate.inputs['Vector'])
    encode = tree.nodes.new('ShaderNodeVectorMath')
    encode.operation = 'ADD'
    encode.inputs[1].default_value = (1, 1, 1)
    tree.links.new(interpolate.outputs['Vector'], encode.inputs[0])
    tree.links.new(encode.outputs['Vector'], emission.inputs['Color'])
    samples = render_samples(scene, filepath, probes)
    for probe, normal, actual in zip(probes, normals, samples):
        expected = tuple(component + 1 for component in normal)
        assert max(abs(a - b) for a, b in zip(expected, actual)) < MATCH_TOLERANCE, (
            'folded quad Geometric Normal', probe, expected, actual)
    print(f'Folded quad Geometric Normal: probes {probes}, vertex {samples}')


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene

    material = bpy.data.materials.new('Vertex Interpolate test')
    tree = material.node_tree
    tree.nodes.clear()
    interpolate = tree.nodes.new('ShaderNodeVertexInterpolate')
    check_sockets(interpolate)
    assert hasattr(bpy.types, 'ShaderNodeVertexSample'), 'Vertex Sample node is not registered'
    sample = tree.nodes.new('ShaderNodeVertexSample')
    check_sockets(sample, **{'Shading Normal': 'VECTOR', 'Geometric Normal': 'VECTOR'})
    emission = tree.nodes.new('ShaderNodeEmission')
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission.outputs[0], output.inputs['Surface'])

    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 8
    scene.eevee.use_raytracing = False
    scene.render.resolution_x = scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = True
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'

    camera = bpy.data.cameras.new('Camera')
    camera.type = 'PERSP'
    camera.sensor_fit = 'HORIZONTAL'
    camera.sensor_width = camera.lens = 36.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)

    # The camera looks along -Z. Unequal depths make screen-space interpolation incorrect.
    mesh = bpy.data.meshes.new('Tilted triangle')
    mesh.from_pydata([(-0.72, -0.64, -2.0), (1.8, -1.35, -5.0), (0.0, 2.72, -8.0)], [], [(0, 1, 2)])
    mesh.materials.append(material)
    obj = bpy.data.objects.new(mesh.name, mesh)
    scene.collection.objects.link(obj)

    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'vertex_interpolate.exr'
        check_interpolation(scene, mesh, interpolate, sample, emission, filepath, 'Value', (0.10, 0.93, 0.45))
        check_interpolation(scene, mesh, interpolate, sample, emission, filepath, 'Vector',
                            ((0.10, 0.90, 0.20), (0.90, 0.20, 0.35), (0.30, 0.40, 0.95)))
        check_vertex_sample(scene, mesh, interpolate, sample, emission, filepath)
        check_folded_geometric_normal(scene, obj, interpolate, sample.outputs['Geometric Normal'], emission, filepath)


if __name__ == '__main__':
    main()
