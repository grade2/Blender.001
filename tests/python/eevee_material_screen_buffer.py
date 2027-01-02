# SPDX-FileCopyrightText: 2027 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check same-sample screen buffers on opaque EEVEE meshes."""

import tempfile
from pathlib import Path

import bpy
import numpy as np

WIDTH, HEIGHT = 64, 32


def setup():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 1
    scene.render.resolution_x = WIDTH
    scene.render.resolution_y = HEIGHT
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.film_transparent = True
    camera = bpy.data.cameras.new('Camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = WIDTH
    scene.camera = bpy.data.objects.new('Camera', camera)
    scene.collection.objects.link(scene.camera)
    scene.camera.location = (WIDTH / 2, HEIGHT / 2, 10)


def quad(material, x0, y0, x1, y1, z=0):
    # One world unit per pixel, with the origin at the bottom left of the image.
    mesh = bpy.data.meshes.new('Quad')
    mesh.from_pydata([(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)], [], [(0, 1, 2, 3)])
    mesh.materials.append(material)
    obj = bpy.data.objects.new('Quad', mesh)
    bpy.context.scene.collection.objects.link(obj)
    return obj


def emission(method):
    material = bpy.data.materials.new('Material')
    material.surface_render_method = method
    tree = material.node_tree
    tree.nodes.clear()
    shader = tree.nodes.new('ShaderNodeEmission')
    tree.links.new(shader.outputs[0], tree.nodes.new('ShaderNodeOutputMaterial').inputs['Surface'])
    return material, tree, shader.inputs['Color']


def render():
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'material.exr'
        bpy.context.scene.render.filepath = str(path)
        assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
        image = bpy.data.images.load(str(path))
        try:
            width, height = image.size
            return np.array(image.pixels[:]).reshape(height, width, 4)
        finally:
            bpy.data.images.remove(image)


def writer(tree, name, scale='FULL'):
    node = tree.nodes.new('ShaderNodeSetScreenBuffer')
    node.buffer_name = name
    node.resolution_scale = scale
    return node.inputs['Color']


def read(tree, name, dx=0, dy=0):
    node = tree.nodes.new('ShaderNodeReadScreenBuffer')
    node.buffer_name = name
    node.interpolation = 'Closest'
    node.inputs['Pixel Offset'].default_value = (dx, dy, 0)
    return node


def test_coordinates(method):
    setup()
    material, tree, color = emission(method)
    quad(material, 0, 0, WIDTH, HEIGHT)
    window = tree.nodes.new('ShaderNodeTexCoord').outputs['Window']
    # Check the unbuffered input against pixel centers before sampling it through the material.
    tree.links.new(window, color)
    y, x = np.mgrid[0:HEIGHT, 0:WIDTH]
    expected = np.stack(((x + 0.5) / WIDTH, (y + 0.5) / HEIGHT), axis=-1)
    np.testing.assert_allclose(render()[:, :, :2], expected, atol=0.001, err_msg=method + ' input')

    tree.links.new(window, writer(tree, 'Field'))
    reader = read(tree, 'Field')
    tree.links.new(reader.outputs['Color'], color)
    np.testing.assert_allclose(render()[:, :, :2], expected, atol=0.001, err_msg=method + ' default UV')

    uv = tree.nodes.new('ShaderNodeCombineXYZ')
    uv.inputs['X'].default_value = 0.25
    uv.inputs['Y'].default_value = 0.5
    reader.interpolation = 'Linear'
    tree.links.new(uv.outputs[0], reader.inputs['UV'])
    np.testing.assert_allclose(render()[[6, 20], [8, 39], :2], [(0.25, 0.5)] * 2, atol=0.001, err_msg=method)

    reader.buffer_name = 'Missing'
    tree.links.new(reader.outputs['Valid'], color)
    np.testing.assert_allclose(render()[6, 8], (0, 0, 0, 1), atol=0.001, err_msg=method + ' missing writer')


def test_chain(method):
    setup()
    material, tree, color = emission(method)
    mesh = quad(material, 0, 0, WIDTH, HEIGHT).data
    # A point attribute interpolates from (0, 0) to (1, 1) over the quad, just like Window XY.
    ramp = mesh.attributes.new('Ramp', 'FLOAT_VECTOR', 'POINT')
    ramp.data.foreach_set('vector', [0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0])
    attribute = tree.nodes.new('ShaderNodeAttribute')
    attribute.attribute_name = ramp.name

    # Create the consumers first. Only the full-size result is used directly by the surface.
    tree.links.new(read(tree, 'Result', -1, 1).outputs['Color'], color)
    tree.links.new(read(tree, 'Source', 2, -1).outputs['Color'], writer(tree, 'Result'))
    tree.links.new(attribute.outputs['Vector'], writer(tree, 'Source', 'HALF'))

    # Apply the full-resolution offset, then address the half-resolution texel and its neighbor.
    # Keep the samples away from the edges so that neither read needs to clamp.
    y, x = np.mgrid[4:HEIGHT - 4, 4:WIDTH - 4]
    u = ((x - 1) // 2 + 2 + 0.5) / (WIDTH // 2)
    v = ((y + 1) // 2 - 1 + 0.5) / (HEIGHT // 2)
    actual = render()[4:-4, 4:-4, :2]
    np.testing.assert_allclose(actual, np.stack((u, v), axis=-1), atol=0.001, err_msg=method + ' nested')


def test_shared_stages(method):
    setup()
    material, tree, color = emission(method)
    quad(material, 0, 0, WIDTH, HEIGHT)
    source = writer(tree, 'Source', 'QUARTER')
    source.node.format = 'RG32F'
    tree.links.new(tree.nodes.new('ShaderNodeTexCoord').outputs['Window'], source)
    # A and B are independent consumers of Source. Both must survive until the join.
    for name, offset in (('A', -1), ('B', 1)):
        dest = writer(tree, name)
        dest.node.format = 'R16F'
        tree.links.new(read(tree, 'Source', offset).outputs['Value'], dest)
    combine = tree.nodes.new('ShaderNodeCombineXYZ')
    for axis, name in enumerate(('A', 'B', 'Source')):
        tree.links.new(read(tree, name).outputs['Value'], combine.inputs[axis])
    join = writer(tree, 'Join', 'EIGHTH')
    join.node.format = 'RGBA32F'
    tree.links.new(combine.outputs[0], join)
    tree.links.new(read(tree, 'Join').outputs['Color'], color)
    np.testing.assert_allclose(render()[12, 25, :3], np.array([24, 32, 28]) / WIDTH, atol=0.001,
                               err_msg=method + ' diamond')

    # Reject the indirect cycle but keep the independent source live for the final pass.
    tree.links.new(read(tree, 'LoopB').outputs['Value'], writer(tree, 'LoopA'))
    tree.links.new(read(tree, 'LoopA').outputs['Value'], writer(tree, 'LoopB'))
    tree.links.new(read(tree, 'LoopA').outputs['Valid'], combine.inputs[0])
    tree.links.new(read(tree, 'LoopB').outputs['Value'], combine.inputs[1])
    tree.links.new(combine.outputs[0], color)
    np.testing.assert_allclose(render()[12, 25, :3], [0, 0, 26 / WIDTH], atol=0.001,
                               err_msg=method + ' isolated cycle')


def test_bump_normal(method):
    setup()
    material, tree, color = emission(method)
    quad(material, 0, 0, WIDTH, HEIGHT)
    material.displacement_method = 'BUMP'
    geometry = tree.nodes.new('ShaderNodeNewGeometry')
    xyz = tree.nodes.new('ShaderNodeSeparateXYZ')
    tree.links.new(geometry.outputs['Position'], xyz.inputs[0])
    displacement = tree.nodes.new('ShaderNodeDisplacement')
    displacement.inputs['Scale'].default_value = -1.0
    tree.links.new(xyz.outputs[0], displacement.inputs['Height'])
    output = next(n for n in tree.nodes if n.type == 'OUTPUT_MATERIAL')
    tree.links.new(displacement.outputs[0], output.inputs['Displacement'])
    tree.links.new(geometry.outputs['Normal'], color)
    expected = render()[8, 20, :3]
    np.testing.assert_allclose(expected, [2 ** -0.5, 0, 2 ** -0.5], atol=0.002)
    tree.links.new(geometry.outputs['Normal'], writer(tree, 'Tilt'))
    tree.links.new(read(tree, 'Tilt').outputs['Color'], color)
    np.testing.assert_allclose(render()[8, 20, :3], expected, atol=0.002, err_msg=method + ' bump')


def test_odd_size():
    setup()
    material, tree, color = emission('DITHERED')
    quad(material, -2, -2, WIDTH + 2, HEIGHT + 2)
    width, height = WIDTH + 1, HEIGHT + 1
    bpy.context.scene.render.resolution_x = width
    bpy.context.scene.render.resolution_y = height
    source = writer(tree, 'Window')
    tree.links.new(tree.nodes.new('ShaderNodeTexCoord').outputs['Window'], source)
    tree.links.new(read(tree, 'Window').outputs['Color'], color)

    def centers(size, divisor):
        # Average the full-size pixels that address the same normalized texel.
        uv = (np.arange(size) + 0.5) / size
        index = (uv * ((size + divisor - 1) // divisor)).astype(int)
        return (np.bincount(index, uv) / np.bincount(index))[index]

    for scale, divisor in (('HALF', 2), ('QUARTER', 4), ('EIGHTH', 8)):
        source.node.resolution_scale = scale
        expected = np.stack(np.meshgrid(centers(width, divisor), centers(height, divisor)), axis=-1)
        np.testing.assert_allclose(render()[:, :, :2], expected, atol=0.001, err_msg=scale)


def test_current_vertex_field():
    setup()
    # Current vertex field statistics are supported on the deferred path.
    material, tree, color = emission('DITHERED')
    quad(material, 0, 0, WIDTH, HEIGHT)
    field = tree.nodes.new('ShaderNodeSetFrameBuffer')
    stats = tree.nodes.new('ShaderNodeVertexFieldStatistics')
    field.buffer_name = stats.buffer_name = 'Indices'
    stats.frame_source = 'CURRENT'
    tree.links.new(tree.nodes.new('ShaderNodeVertexInfo').outputs['Vertex Index'], field.inputs['Value'])

    # Only the screen writer uses the field. The surface must see its current mean on frame one.
    screen = tree.nodes.new('ShaderNodeSetScreenBuffer')
    screen.buffer_name = 'Mean'
    screen.data_type = 'FLOAT'
    screen.format = 'R32F'
    tree.links.new(stats.outputs['Mean'], screen.inputs['Value'])
    tree.links.new(read(tree, 'Mean').outputs['Value'], color)
    np.testing.assert_allclose(render()[:, :, :3], 1.5, atol=0.001, err_msg='mean of vertex indices 0..3')


def probe_material(method):
    material, tree, color = emission(method)
    tree.links.new(tree.nodes.new('ShaderNodeObjectInfo').outputs['Color'], writer(tree, 'Field'))
    own = read(tree, 'Field')
    neighbor = read(tree, 'Field', WIDTH // 2)
    channels = tree.nodes.new('ShaderNodeCombineXYZ')
    tree.links.new(own.outputs['Value'], channels.inputs['X'])
    tree.links.new(neighbor.outputs['Value'], channels.inputs['Y'])
    tree.links.new(neighbor.outputs['Valid'], channels.inputs['Z'])
    tree.links.new(channels.outputs[0], color)
    return material


def test_forward_occluder():
    setup()
    surface = probe_material('DITHERED')
    quad(surface, 0, 0, WIDTH, HEIGHT).color = (0.75, 0, 0, 1)
    front, _, color = emission('BLENDED')
    color.default_value = (1, 0, 0.5, 1)
    quad(front, WIDTH // 2, 0, WIDTH, HEIGHT, z=1)
    image = render()
    # Forward draws later, but its opaque geometry already occludes the neighbor probe.
    np.testing.assert_allclose(image[12, 9], (0.75, 0, 1, 1), atol=0.001)
    np.testing.assert_allclose(image[12, 41], (1, 0, 0.5, 1), atol=0.001)


def test_visibility(method):
    setup()
    # The left half probes four strips on the right: A, occluded A, B and empty space.
    # Each material writes the same name. Different object colors distinguish the two writes.
    a = probe_material(method)
    b = probe_material(method)
    quad(a, 0, 0, 32, 16).color = (0.125, 0, 0, 1)
    quad(b, 0, 16, 32, 32).color = (0.375, 0, 0, 1)
    quad(a, 32, 0, 48, 32).color = (0.625, 0, 0, 1)
    quad(b, 48, 0, 56, 32).color = (0.875, 0, 0, 1)
    cover, _, color = emission('DITHERED')
    color.default_value = (1, 0, 0.5, 1)
    quad(cover, 40, 0, 48, 32, z=1)

    image = render()
    np.testing.assert_allclose(image[8, 44], (1, 0, 0.5, 1), atol=0.001)
    np.testing.assert_allclose(image[8, 60], (0, 0, 0, 0), atol=0.001)
    # Red is the probe itself, green is the remote value, blue is buffer existence, not coverage.
    columns = [4, 12, 20, 28]
    np.testing.assert_allclose(image[8, columns, :3],
                               [(0.125, 0.625, 1), (0.125, 0, 1), (0.125, 0, 1), (0.125, 0, 1)],
                               atol=0.001, err_msg=method + ' material A')
    np.testing.assert_allclose(image[24, columns, :3],
                               [(0.375, 0, 1), (0.375, 0, 1), (0.375, 0.875, 1), (0.375, 0, 1)],
                               atol=0.001, err_msg=method + ' material B')


if __name__ == '__main__':
    # Pure emission keeps the forward (BLENDED) path opaque.
    for method in ('DITHERED', 'BLENDED'):
        test_coordinates(method)
        test_chain(method)
        test_visibility(method)
        test_shared_stages(method)
        test_bump_normal(method)
    test_odd_size()
    test_forward_occluder()
    test_current_vertex_field()
    print('EEVEE material screen buffers passed')
