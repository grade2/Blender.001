# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""EEVEE pixel tests for same-frame vertex fields and previous-frame history.

Run with blender -b --factory-startup --python-exit-code 1 -P this_file.py.
"""

import runpy
from pathlib import Path


RenderCase = runpy.run_path(str(Path(__file__).with_name('eevee_material_frame_buffer_indexed.py')))['RenderCase']
STATISTICS = 'ShaderNodeVertexFieldStatistics'
NEIGHBORHOOD = 'ShaderNodeVertexFieldNeighborhood'


def field(case, node_type, name='source'):
    node = case.nodes.new(node_type)
    node.buffer_name = name
    return node


def current(node):
    assert node.frame_source == 'PREVIOUS', node.bl_idname
    node.frame_source = 'CURRENT'
    return node.outputs


def write_ramp(case):
    # Quad in point order: 1/8, 2/8, 3/8, 4/8. Only 1 and 3 are neighbors of 0.
    index = case.nodes.new('ShaderNodeVertexInfo').outputs['Vertex Index']
    ramp = case.math('MULTIPLY', case.math('ADD', index, 1), .125)
    case.write('source', ramp)
    return ramp.node.inputs[1]


def test_previous_history():
    case = RenderCase('default previous history')
    write_ramp(case)
    read = case.read('source', .0625, index=2)
    stats = field(case, STATISTICS)
    local = field(case, NEIGHBORHOOD)
    # Store the local result in the vertex domain, then read it one frame later.
    case.write('saved', local.outputs['Mean'])
    saved = case.read('saved', .75, index=0)
    case.display(case.combine(read.outputs['Value'], stats.outputs['Mean'], saved.outputs['Value']))
    case.sequence({1: (.0625, 0, .75), 2: (.375, .3125, 0), 3: (.375, .3125, .375)})
    for node in (read, stats, local):
        assert hasattr(node, 'frame_source'), f'{node.bl_idname} lacks frame_source'
        assert node.frame_source == 'PREVIOUS', node.bl_idname


def test_current_statistics_surface():
    case = RenderCase('current statistics on surface')
    scale = write_ramp(case)
    stats = current(field(case, STATISTICS))
    case.display(case.combine(stats['Min'], stats['Max'], stats['Mean']))
    case.sequence({1: (.125, .5, .3125)})
    # Repeat frame 1 with a changed writer input, without advancing the timeline.
    scale.default_value = .25
    case.sequence({1: (.25, 1, .625)})


def test_current_neighborhood_surface():
    case = RenderCase('current neighborhood on surface')
    # Each corner has one left and one right neighbor. The interpolated mean
    # is constant across the quad, regardless of the rasterization diagonal.
    coords = case.nodes.new('ShaderNodeTexCoord')
    x = case.separate(coords.outputs['Generated'])['X']
    case.write('source', case.math('ADD', case.math('MULTIPLY', x, .5), .125))
    local = current(field(case, NEIGHBORHOOD))
    case.display(case.combine(local['Mean'], local['Count'], local['Valid']))
    case.sequence({1: (.375, 2, 1)})


def test_current_index_and_previous():
    case = RenderCase('current and previous indexed reads of one field')
    write_ramp(case)
    read = current(case.read('source', .0625, index=3))
    previous = case.read('source', .25, index=3)
    case.display(case.combine(read['Value'], read['Valid'], previous.outputs['Value']))
    case.sequence({1: (.5, 1, .25), 2: (.5, 1, .5)})


def test_current_writer_dependency():
    case = RenderCase('current fields drive another writer')
    # Create the consumer first. At point 0 the sum of neighbor differences
    # is (2/8 - 1/8) + (4/8 - 1/8) = 1/2. The global mean is 5/16.
    result = current(case.read('derived', .0625, index=0))
    local = current(field(case, NEIGHBORHOOD))
    stats = current(field(case, STATISTICS))
    case.write('derived', case.math('ADD', local['Difference Sum'], stats['Mean']))
    write_ramp(case)
    case.display(case.combine(result['Value'], result['Valid'], stats['Valid']))
    case.sequence({1: (.8125, 1, 1)})


def test_jump_and_feedback():
    case = RenderCase('current after a timeline gap')
    case.scene.eevee.taa_render_samples = 1
    previous = case.read('source', .125).outputs
    case.write('source', case.math('ADD', previous['Value'], .25))
    stats = current(field(case, STATISTICS))
    case.display(case.combine(stats['Mean'], stats['Valid'], previous['Valid']))
    case.sequence({1: (.375, 1, 0), 4: (.375, 1, 0)}, step=3)
    case.sequence({1: (.375, 1, 0), 2: (.625, 1, 1), 3: (.875, 1, 1)})


def test_current_vector():
    case = RenderCase('current indexed vector')
    index = case.nodes.new('ShaderNodeVertexInfo').outputs['Vertex Index']
    case.write('vector', case.combine(.125, case.math('MULTIPLY', index, .25), .75), 'VECTOR')
    read = current(case.read('vector', (0, 0, 0), 'VECTOR', index=2))
    case.display(read['Vector'])
    case.sequence({1: (.125, .5, .75)})


def test_workgroup_reduction():
    # Odd-sized grid, more than one reduction group, plus three unwritten points.
    n = 257
    verts = [(2 * x / (n - 1) - 1, 2 * y / (n - 1) - 1, 0)
             for y in range(n) for x in range(n)]
    faces = [(i, i + 1, i + n + 1, i + n) for i in range(n * (n - 1)) if i % n != n - 1]
    case = RenderCase('workgroup reduction', verts + [(0, 0, 0)] * 3, faces=faces)
    index = case.nodes.new('ShaderNodeVertexInfo').outputs['Vertex Index']
    case.write('source', case.math('ADD', case.math('MULTIPLY', index, 1 / 65536), -.25))
    stats = current(field(case, STATISTICS))
    prev = field(case, STATISTICS).outputs
    case.display(case.combine(case.math('ADD', stats['Min'], .5), stats['Max'], stats['Mean']))
    case.sequence({1: (.25, .7578125, .25390625)})
    case.display(case.combine(prev['Mean'], case.math('DIVIDE', prev['Count'], n * n), prev['Valid']))
    case.sequence({1: (0, 0, 0), 2: (.25390625, 1, 1)})


def test_invalid_current_cycle():
    case = RenderCase('current cycle invalidates only its participants')
    a = current(case.read('A', .25, index=0))
    b = current(case.read('B', .5, index=1))
    case.write('A', case.math('ADD', b['Value'], .125))
    case.write('B', case.math('ADD', a['Value'], .125))
    case.write('independent', .75)
    good = current(case.read('independent', index=0))
    case.display(case.combine(a['Value'], case.math('ADD', a['Valid'], b['Valid']), good['Value']))
    case.sequence({1: (.25, 0, .75), 2: (.25, 0, .75)})


if __name__ == '__main__':
    test_previous_history()
    test_current_statistics_surface()
    test_current_neighborhood_surface()
    test_current_index_and_previous()
    test_current_writer_dependency()
    test_jump_and_feedback()
    test_current_vector()
    test_workgroup_reduction()
    test_invalid_current_cycle()
    print('Current vertex field numerical tests: PASS', flush=True)
