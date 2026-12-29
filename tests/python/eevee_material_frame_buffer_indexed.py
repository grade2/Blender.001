# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Numerical EEVEE tests for typed, simultaneous, mesh-indexed material state.

Run with --background --factory-startup --gpu-backend vulkan (or opengl)
--python-exit-code 1 --python this_file. No reference images are required.
"""

import math
import runpy
import tempfile
from pathlib import Path

import bpy


TOLERANCE = 0.008


def test_typed_state_interface():
    material = bpy.data.materials.new("Indexed interface")
    material.use_nodes = True
    nodes = material.node_tree.nodes
    read = nodes.new("ShaderNodeReadFrameBuffer")
    write = nodes.new("ShaderNodeSetFrameBuffer")
    # Keep this first: the preserved scalar-only executable must fail here.
    assert hasattr(read, "data_type"), "Read Frame Buffer lacks typed-state data_type"
    assert hasattr(write, "data_type"), "Set Frame Buffer lacks typed-state data_type"
    assert read.data_type == write.data_type == 'FLOAT'
    assert read.address_mode == 'CURRENT'
    assert read.inputs['Initial Value'].type == 'VALUE'
    assert read.outputs['Value'].type == write.inputs['Value'].type == 'VALUE'
    for node in (read, write):
        node.data_type = 'VECTOR'
    assert read.inputs['Initial Vector'].type == 'VECTOR'
    assert read.outputs['Vector'].type == write.inputs['Vector'].type == 'VECTOR'
    read.address_mode = 'INDEX'
    assert read.inputs['Index'].type == 'INT'
    assert read.outputs.get('Valid') is not None
    assert read.outputs['Valid'].type == 'VALUE'
    info = nodes.new('ShaderNodeVertexInfo')
    neighbor = nodes.new('ShaderNodeVertexNeighbor')
    for name in ('Vertex Index', 'Vertex Count'):
        assert info.outputs[name].type == 'INT'
    for name in ('Vertex Index', 'Neighbor Ordinal'):
        assert neighbor.inputs[name].type == 'INT'
    for name in ('Neighbor Index', 'Neighbor Count'):
        assert neighbor.outputs[name].type == 'INT'
    assert neighbor.outputs.get('Valid') is not None
    assert neighbor.outputs['Valid'].type == 'VALUE'
    bpy.data.materials.remove(material)


class RenderCase:
    """A new material per case prevents history from leaking between tests."""

    def __init__(self, label, vertices=None, edges=(), faces=None):
        self.label = label
        scene = self.scene = bpy.context.scene
        for obj in list(scene.objects):
            bpy.data.objects.remove(obj, do_unlink=True)
        scene.render.engine = 'BLENDER_EEVEE'
        scene.eevee.taa_render_samples = 4
        scene.render.resolution_x = scene.render.resolution_y = 64
        scene.render.resolution_percentage = 100
        scene.render.image_settings.file_format = 'OPEN_EXR'
        scene.render.image_settings.color_depth = '32'
        scene.render.film_transparent = False
        scene.render.use_simplify = False
        camera_data = bpy.data.cameras.new(label)
        camera = bpy.data.objects.new(label + ' camera', camera_data)
        scene.collection.objects.link(camera)
        camera.location = (0, 0, 4)
        camera_data.type = 'ORTHO'
        camera_data.ortho_scale = 3.0
        scene.camera = camera
        mesh = bpy.data.meshes.new(label)
        if vertices is None:
            vertices = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
        if faces is None:
            faces = [(0, 1, 2, 3)]
        mesh.from_pydata(vertices, edges, faces)
        mesh.update()
        self.mesh = mesh
        self.obj = bpy.data.objects.new(label, mesh)
        scene.collection.objects.link(self.obj)
        self.material = bpy.data.materials.new(label)
        self.material.use_nodes = True
        mesh.materials.append(self.material)
        self.nodes = self.material.node_tree.nodes
        self.links = self.material.node_tree.links
        self.nodes.clear()
        output = self.nodes.new('ShaderNodeOutputMaterial')
        self.emission = self.nodes.new('ShaderNodeEmission')
        self.links.new(self.emission.outputs[0], output.inputs['Surface'])

    def read(self, name, initial=0.0, data_type='FLOAT', index=None):
        node = self.nodes.new('ShaderNodeReadFrameBuffer')
        node.buffer_name = name
        node.data_type = data_type
        node.inputs['Initial Vector' if data_type == 'VECTOR' else 'Initial Value'].default_value = initial
        if index is not None:
            node.address_mode = 'INDEX'
            self.connect(index, node.inputs['Index'])
        return node

    def write(self, name, value, data_type='FLOAT'):
        node = self.nodes.new('ShaderNodeSetFrameBuffer')
        node.buffer_name = name
        node.data_type = data_type
        self.connect(value, node.inputs['Vector' if data_type == 'VECTOR' else 'Value'])
        return node

    def connect(self, value, socket):
        if isinstance(value, bpy.types.NodeSocket):
            self.links.new(value, socket)
        else:
            socket.default_value = value

    def math(self, operation, a, b):
        node = self.nodes.new('ShaderNodeMath')
        node.operation = operation
        self.connect(a, node.inputs[0])
        self.connect(b, node.inputs[1])
        return node.outputs[0]

    def vector_add(self, a, b):
        node = self.nodes.new('ShaderNodeVectorMath')
        node.operation = 'ADD'
        self.connect(a, node.inputs[0])
        self.connect(b, node.inputs[1])
        return node.outputs['Vector']

    def combine(self, x, y, z):
        node = self.nodes.new('ShaderNodeCombineXYZ')
        for value, socket in zip((x, y, z), node.inputs):
            self.connect(value, socket)
        return node.outputs['Vector']

    def separate(self, vector):
        node = self.nodes.new('ShaderNodeSeparateXYZ')
        self.connect(vector, node.inputs[0])
        return node.outputs

    def display(self, color):
        self.connect(color, self.emission.inputs['Color'])

    def sequence(self, expected, step=1):
        scene = self.scene
        scene.frame_start, scene.frame_end = 1, max(expected)
        scene.frame_step = step
        with tempfile.TemporaryDirectory() as tmp:
            scene.render.filepath = str(Path(tmp) / 'frame_')
            bpy.ops.render.render(animation=True)
            for frame, rgb in expected.items():
                image = bpy.data.images.load(str(Path(tmp) / f'frame_{frame:04}.exr'), check_existing=False)
                try:
                    actual = tuple(image.pixels[(32 * 64 + 32) * 4 + c] for c in range(3))
                    print(f'Indexed material buffer {self.label} frame {frame}: {actual}, expected {rgb}', flush=True)
                    assert all(math.isfinite(a) and abs(a - e) <= TOLERANCE
                               for a, e in zip(actual, rgb)), (self.label, frame, actual, rgb)
                finally:
                    bpy.data.images.remove(image)


def test_independent_scalars_and_vector():
    case = RenderCase('independent scalar pair and vector')
    a = case.read('scalar A', .1)
    b = case.read('scalar B', .3)
    v = case.read('vector A', (.2, .4, .6), 'VECTOR')
    case.write('scalar A', case.math('ADD', a.outputs['Value'], .05))
    case.write('scalar B', case.math('ADD', b.outputs['Value'], .1))
    case.write('vector A', case.vector_add(v.outputs['Vector'], (.01, .02, .03)), 'VECTOR')
    z = case.separate(v.outputs['Vector'])['Z']
    case.display(case.combine(a.outputs['Value'], b.outputs['Value'], z))
    case.sequence({1: (.1, .3, .6), 2: (.15, .4, .63), 3: (.2, .5, .66)})


def test_independent_vectors():
    case = RenderCase('independent vector pair all components')
    a = case.read('vector A', (.1, .2, .3), 'VECTOR')
    b = case.read('vector B', (.4, .3, .2), 'VECTOR')
    case.write('vector A', case.vector_add(a.outputs['Vector'], (.01, .02, .03)), 'VECTOR')
    case.write('vector B', case.vector_add(b.outputs['Vector'], (.04, .03, .02)), 'VECTOR')
    case.display(case.vector_add(a.outputs['Vector'], b.outputs['Vector']))
    case.sequence({1: (.5, .5, .5), 2: (.55, .55, .55), 3: (.6, .6, .6)})


def test_cross_coupled_states(reverse):
    case = RenderCase('cross coupled states reverse=' + str(reverse))
    a = case.read('scalar A', .1)
    b = case.read('scalar B', .4)
    v = case.read('vector A', (.1, .2, .3), 'VECTOR')
    w = case.read('vector B', (.4, .3, .2), 'VECTOR')
    writes = [('scalar A', case.math('ADD', b.outputs['Value'], .01), 'FLOAT'),
              ('scalar B', case.math('ADD', a.outputs['Value'], .02), 'FLOAT'),
              ('vector A', case.vector_add(w.outputs['Vector'], (.01, .02, .03)), 'VECTOR'),
              ('vector B', case.vector_add(v.outputs['Vector'], (.04, .03, .02)), 'VECTOR')]
    for name, value, data_type in reversed(writes) if reverse else writes:
        case.write(name, value, data_type)
    # Unequal component weights distinguish swapped vector state slots.
    vz = case.separate(v.outputs['Vector'])['Z']
    wz = case.separate(w.outputs['Vector'])['Z']
    case.display(case.combine(a.outputs['Value'], b.outputs['Value'],
                              case.math('ADD', vz, case.math('MULTIPLY', wz, 2.0))))
    case.sequence({1: (.1, .4, .7), 2: (.41, .12, .87), 3: (.13, .43, .85)})


def test_mixed_type_cross_coupling():
    case = RenderCase('scalar vector simultaneous cross coupling')
    a = case.read('scalar', .1)
    v = case.read('vector', (.4, .5, .6), 'VECTOR')
    case.write('scalar', case.math('ADD', case.separate(v.outputs['Vector'])['X'], .01))
    case.write('vector', case.vector_add(case.combine(a.outputs['Value'], .2, .3), (.02, .03, .04)), 'VECTOR')
    case.display(case.combine(a.outputs['Value'], case.separate(v.outputs['Vector'])['X'],
                              case.separate(v.outputs['Vector'])['Z']))
    case.sequence({1: (.1, .4, .6), 2: (.41, .12, .34), 3: (.13, .43, .34)})


def test_indexed_bounds():
    for index, value, valid in ((0, .1, 1), (3, .4, 1), (-1, .125, 0), (4, .125, 0)):
        case = RenderCase('indexed bounds ' + str(index))
        info = case.nodes.new('ShaderNodeVertexInfo')
        value_at_vertex = case.math('MULTIPLY', case.math('ADD', info.outputs['Vertex Index'], 1), .1)
        case.write('indexed', value_at_vertex)
        read = case.read('indexed', .125, index=index)
        # Vertex Info is a vertex operation. Store its count, then inspect via Read.
        case.write('count', case.math('MULTIPLY', info.outputs['Vertex Count'], .1))
        count = case.read('count', .05, index=0)
        case.display(case.combine(read.outputs['Value'], read.outputs['Valid'], count.outputs['Value']))
        case.sequence({1: (.125, 0, .05), 2: (value, valid, .4), 3: (value, valid, .4)})


def test_indexed_vectors():
    case = RenderCase('indexed vector components')
    info = case.nodes.new('ShaderNodeVertexInfo')
    x = case.math('MULTIPLY', info.outputs['Vertex Index'], .1)
    case.write('vector', case.combine(x, case.math('ADD', x, .2), case.math('ADD', x, .4)), 'VECTOR')
    read = case.read('vector', (.05, .15, .25), 'VECTOR', index=3)
    case.display(read.outputs['Vector'])
    case.sequence({1: (.05, .15, .25), 2: (.3, .5, .7)})


def test_quad_neighbors():
    # A single quad has edges 0-1-2-3-0. Triangulation may NOT add neighbor 2 at 0.
    for ordinal, index, valid in ((0, 1, 1), (1, 3, 1), (2, -1, 0), (-1, -1, 0)):
        case = RenderCase('quad neighbor ordinal ' + str(ordinal))
        neighbor = case.nodes.new('ShaderNodeVertexNeighbor')
        neighbor.inputs['Vertex Index'].default_value = 0
        neighbor.inputs['Neighbor Ordinal'].default_value = ordinal
        # Keep topology operations in the vertex domain and inspect the stored result.
        encoded = case.combine(case.math('MULTIPLY', case.math('ADD', neighbor.outputs['Neighbor Index'], 1), .1),
                               case.math('MULTIPLY', neighbor.outputs['Neighbor Count'], .1),
                               neighbor.outputs['Valid'])
        case.write('neighbors', encoded, 'VECTOR')
        probe = case.read('neighbors', (.05, .05, .05), 'VECTOR', index=0)
        case.display(probe.outputs['Vector'])
        case.sequence({1: (.05, .05, .05), 2: ((index + 1) * .1, .2, valid),
                       3: ((index + 1) * .1, .2, valid)})


def test_neighbor_feedback():
    case = RenderCase('neighbor indexed propagation')
    info = case.nodes.new('ShaderNodeVertexInfo')
    neighbor = case.nodes.new('ShaderNodeVertexNeighbor')
    case.links.new(info.outputs['Vertex Index'], neighbor.inputs['Vertex Index'])
    neighbor.inputs['Neighbor Ordinal'].default_value = 0
    initial = case.math('MULTIPLY', case.math('ADD', info.outputs['Vertex Index'], 1), .1)
    previous_neighbor = case.read('propagation', index=neighbor.outputs['Neighbor Index'])
    case.links.new(initial, previous_neighbor.inputs['Initial Value'])
    case.write('propagation', previous_neighbor.outputs['Value'])
    # Probe vertex 0 uniformly so interpolation cannot hide addressing mistakes.
    probe = case.read('propagation', .05, index=0)
    case.display(case.combine(probe.outputs['Value'], probe.outputs['Valid'], .25))
    # At frame 1 each writer stores its OWN fallback. At frame 2 vertex 0 copies
    # previous vertex 1 (.2); frame 3 copies vertex 1's previous vertex 0 (.1).
    case.sequence({1: (.05, 0, .25), 2: (.1, 1, .25), 3: (.2, 1, .25), 4: (.1, 1, .25)})


def test_invalid_state_isolation():
    for conflict in ('duplicate writer', 'type conflict'):
        case = RenderCase('invalid state isolation ' + conflict)
        good = case.read('healthy', .1)
        bad = case.read('invalid', .25, index=0)
        case.write('healthy', case.math('ADD', good.outputs['Value'], .1))
        case.write('invalid', .7)
        if conflict == 'duplicate writer':
            case.write('invalid', .9)
        else:
            # A typed reader is enough to make the same full name ambiguous.
            vector = case.read('invalid', (.6, .7, .8), 'VECTOR', index=0)
            # Keep both typed reads live in the surface graph.
            bad_value = case.math('ADD', bad.outputs['Value'],
                                  case.separate(vector.outputs['Vector'])['X'])
        if conflict == 'duplicate writer':
            bad_value = bad.outputs['Value']
        case.display(case.combine(good.outputs['Value'], bad_value, bad.outputs['Valid']))
        fallback = .25 if conflict == 'duplicate writer' else .85
        case.sequence({1: (.1, fallback, 0), 2: (.2, fallback, 0), 3: (.3, fallback, 0)})


def test_missing_state():
    case = RenderCase('missing state remains invalid')
    good = case.read('healthy', .1)
    missing = case.read('never written', .375, index=0)
    case.write('healthy', case.math('ADD', good.outputs['Value'], .1))
    case.display(case.combine(good.outputs['Value'], missing.outputs['Value'], missing.outputs['Valid']))
    case.sequence({1: (.1, .375, 0), 2: (.2, .375, 0), 3: (.3, .375, 0)})


def test_corner_to_point_mapping():
    # Six render corners refer to four points in a deliberately different order.
    # UV seams must not turn a corner identity into the point used for history.
    case = RenderCase('exact point identity across UV seam', faces=[(2, 0, 1), (0, 2, 3)])
    uv = case.mesh.uv_layers.new(name='Seam UV')
    for loop, item in enumerate(uv.data):
        item.uv = ((loop % 3) * .25, (loop // 3) * .75)
    info = case.nodes.new('ShaderNodeVertexInfo')
    point_value = case.math('MULTIPLY', case.math('ADD', info.outputs['Vertex Index'], 1), .1)
    case.write('point identity', point_value)
    read = case.read('point identity', .125, index=3)
    case.display(case.combine(read.outputs['Value'], read.outputs['Valid'], .25))
    case.sequence({1: (.125, 0, .25), 2: (.4, 1, .25), 3: (.4, 1, .25)})


def test_loose_point_unavailable():
    # Point 4 exists in the evaluated mesh, but belongs to no material face.
    # Thus it is in bounds and has no writer for this material slot.
    vertices = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0), (0, 0, 0)]
    case = RenderCase('loose point has no material writer', vertices=vertices)
    case.write('state', .8)
    loose = case.read('state', .225, index=4)
    visible = case.read('state', .125, index=0)
    case.display(case.combine(loose.outputs['Value'], loose.outputs['Valid'], visible.outputs['Value']))
    case.sequence({1: (.225, 0, .125), 2: (.225, 0, .8), 3: (.225, 0, .8)})


def test_edge_only_topology_reset():
    # Keep point, edge, face and corner counts fixed. Only one loose edge's
    # endpoint changes, so a fingerprint based on counts alone must fail here.
    vertices = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0),
                (3, 0, 0), (4, 0, 0), (5, 0, 0)]
    case = RenderCase('edge endpoints invalidate history', vertices=vertices, edges=[(4, 5)])
    read = case.read('state', .2)
    case.write('state', case.math('ADD', read.outputs['Value'], .1))
    case.display(case.combine(read.outputs['Value'], .25, .5))
    edited = False

    def change_edge(scene, depsgraph=None):
        nonlocal edited
        if scene.frame_current == 3 and not edited:
            edited = True
            before = (len(case.mesh.vertices), len(case.mesh.edges), len(case.mesh.polygons))
            case.mesh.clear_geometry()
            case.mesh.from_pydata(vertices, [(4, 6)], [(0, 1, 2, 3)])
            case.mesh.update()
            assert before == (len(case.mesh.vertices), len(case.mesh.edges), len(case.mesh.polygons))

    bpy.app.handlers.frame_change_pre.append(change_edge)
    try:
        case.sequence({1: (.2, .25, .5), 2: (.3, .25, .5),
                       3: (.2, .25, .5), 4: (.3, .25, .5)})
        assert edited, 'edge-only topology mutation was not exercised'
    finally:
        bpy.app.handlers.frame_change_pre.remove(change_edge)


def main():
    test_typed_state_interface()
    test_independent_scalars_and_vector()
    test_independent_vectors()
    test_cross_coupled_states(False)
    test_cross_coupled_states(True)
    test_mixed_type_cross_coupling()
    test_indexed_bounds()
    test_indexed_vectors()
    test_quad_neighbors()
    test_neighbor_feedback()
    test_invalid_state_isolation()
    test_missing_state()
    test_corner_to_point_mapping()
    test_loose_point_unavailable()
    test_edge_only_topology_reset()
    # Keep the delivered scalar behavior, skipped-frame reset, interpolation,
    # object isolation and offscreen/occluded feedback in the same acceptance run.
    runpy.run_path(str(Path(__file__).with_name('eevee_material_frame_buffer.py')), run_name='__main__')
    print('Typed indexed material buffer numerical tests: PASS', flush=True)


if __name__ == '__main__':
    main()
