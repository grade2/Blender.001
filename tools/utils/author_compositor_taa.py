# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Export the TAA node-group asset with a Blender build that supports Frame Buffers.

blender --background --factory-startup --python-exit-code 1 \
    --python tools/utils/author_compositor_taa.py -- assets/nodes/compositing_taa.blend
"""

import argparse
from pathlib import Path
import sys

import bpy


GROUP_NAME = "Temporal Anti-Aliasing"
CATALOG_ID = "d45c1e49-afbc-446f-a4c8-b07c95404d1f"
MISSING_MOTION = 10000.0


def create_taa_group():
    tree = bpy.data.node_groups.new(GROUP_NAME, 'CompositorNodeTree')
    tree.description = "Accumulate reprojected history at the end of a scene compositor effect"

    def socket(name, kind, description, default=None, *, limits=None, hide_value=False):
        item = tree.interface.new_socket(name=name, in_out='INPUT', socket_type='NodeSocket' + kind)
        item.description = description
        item.hide_value = hide_value
        if limits:
            item.min_value, item.max_value = limits
        if default is not None:
            item.default_value = default

    tree.interface.new_socket(name="Image", in_out='OUTPUT', socket_type='NodeSocketColor')
    socket("Image", 'Color', "Current scene-linear image from the compositor chain", hide_value=True)
    socket("Motion Vectors", 'Vector',
           "XY current-to-previous motion in image pixels (+X right, +Y up); connect zero for a static image",
           (MISSING_MOTION, MISSING_MOTION, 0.0), hide_value=True)
    socket("Depth", 'Float', "Positive scene depth aligned with Image", -1.0, hide_value=True)
    socket("History Weight", 'Float', "Fraction of valid previous color used in the output", 0.9,
           limits=(0.0, 1.0))
    socket("Depth Threshold", 'Float', "Maximum absolute depth difference, in the units of Depth", 0.01,
           limits=(0.0, 3.402823e38))
    socket("Color Clamp", 'Float', "Strength of clipping history to the current 3 x 3 RGB range", 1.0,
           limits=(0.0, 1.0))
    socket("Reset History", 'Bool', "Ignore previous history on this frame and seed with the current image", False)
    socket("Jitter Offset", 'Vector', "Optional previous-minus-current jitter in XY image pixels", (0.0, 0.0, 0.0))

    def node(kind, label, x, y):
        item = tree.nodes.new(kind)
        item.label = label
        item.location = (x, y)
        item.width = 170
        item.select = False
        return item

    def connect(value, target):
        if isinstance(value, bpy.types.NodeSocket):
            tree.links.new(value, target)
        else:
            target.default_value = value

    def math_op(operation, label, x, y, *values):
        item = node('ShaderNodeMath', label, x, y)
        item.operation = operation
        for value, target in zip(values, item.inputs):
            connect(value, target)
        return item.outputs[0]

    def vector_op(operation, label, x, y, a, b):
        item = node('ShaderNodeVectorMath', label, x, y)
        item.operation = operation
        connect(a, item.inputs[0])
        connect(b, item.inputs['Scale'] if operation == 'SCALE' else item.inputs[1])
        return item.outputs['Vector']

    def history_node(kind, name, label, x, y):
        item = node('CompositorNode' + kind + 'FrameBuffer', label, x, y)
        item.data_type = 'RGBA'
        item.buffer_name = name
        return item

    def displace(value, displacement, label, x, y):
        item = node('CompositorNodeDisplace', label, x, y)
        item.inputs['Interpolation'].default_value = 'Bilinear'
        item.inputs['Extension X'].default_value = 'Clip'
        item.inputs['Extension Y'].default_value = 'Clip'
        connect(value, item.inputs['Image'])
        connect(displacement, item.inputs['Displacement'])
        return item.outputs['Image']

    def separate_color(value, label, x, y):
        item = node('CompositorNodeSeparateColor', label, x, y)
        connect(value, item.inputs['Image'])
        return item.outputs

    def mix_color(factor, a, b, label, x, y):
        item = node('ShaderNodeMix', label, x, y)
        item.data_type = 'RGBA'
        item.clamp_factor = True
        sockets = {s.identifier: s for s in item.inputs}
        connect(factor, sockets['Factor_Float'])
        connect(a, sockets['A_Color'])
        connect(b, sockets['B_Color'])
        return next(s for s in item.outputs if s.identifier == 'Result_Color')

    group_input = node('NodeGroupInput', "Current frame", 0, 0)
    source = group_input.outputs
    current = separate_color(source['Image'], "Current RGBA", 220, 0)

    # Make constant displacements and validity masks cover the image domain too.
    coordinates = node('CompositorNodeImageCoordinates', "Current image domain", 220, -800)
    connect(source['Image'], coordinates.inputs['Image'])
    zero = vector_op('SCALE', "Image-sized zero", 440, -800, coordinates.outputs['Pixel'], 0.0)
    backward = vector_op('ADD', "Motion + jitter", 220, -420, source['Motion Vectors'], source['Jitter Offset'])
    displacement = vector_op('SUBTRACT', "Image displacement", 660, -420, zero, backward)

    previous = history_node('Read', 'taa_color', "Previous resolved color", 660, 0).outputs['Value']
    previous = displace(previous, displacement, "Reproject previous color", 880, 0)
    history_depth = history_node('Read', 'taa_depth', "Previous depth and validity", 660, -700).outputs['Value']
    history_depth = displace(history_depth, displacement, "Reproject depth and validity", 880, -700)
    previous_depth = separate_color(history_depth, "Depth and coverage", 1100, -700)

    # A missing pass also invalidates the frame written to history, so a later
    # frame cannot blend a sample whose motion/depth inputs were absent.
    motion = node('ShaderNodeSeparateXYZ', "Motion XY", 220, -1110)
    connect(source['Motion Vectors'], motion.inputs[0])
    valid_motion = []
    for i, axis in enumerate(('X', 'Y')):
        y = -1110 - i * 260
        magnitude = math_op('ABSOLUTE', "Absolute " + axis, 440, y, motion.outputs[axis])
        valid_motion.append(math_op('LESS_THAN', "Valid " + axis, 660, y, magnitude, MISSING_MOTION))
    valid_motion = math_op('MULTIPLY', "Valid motion", 880, -1110, *valid_motion)
    valid_depth = math_op('GREATER_THAN', "Positive depth", 880, -1370, source['Depth'], 0.0)
    valid = math_op('MULTIPLY', "Valid input passes", 1100, -1110, valid_motion, valid_depth)
    valid_image = math_op('ADD', "Per-pixel validity", 1320, -1370, valid, zero)
    payload = node('CompositorNodeCombineColor', "Depth (red) + validity (alpha)", 1540, -1370)
    connect(source['Depth'], payload.inputs['Red'])
    connect(valid_image, payload.inputs['Alpha'])
    depth_write = history_node('Set', 'taa_depth', "Write current depth and validity", 1760, -1370)
    connect(payload.outputs['Image'], depth_write.inputs['Value'])

    # Route the depth write into the resolve to make it part of the evaluated graph.
    new_depth = separate_color(depth_write.outputs['Value'], "Current depth and validity", 1980, -1370)
    difference = math_op('SUBTRACT', "Depth difference", 2200, -700, new_depth['Red'], previous_depth['Red'])
    difference = math_op('ABSOLUTE', "Absolute depth difference", 2420, -700, difference)
    reject = math_op('GREATER_THAN', "Depth changed", 2640, -700, difference, source['Depth Threshold'])
    accept_depth = math_op('LESS_THAN', "Depth agrees", 2860, -700, reject, 0.5)
    coverage = math_op('GREATER_THAN', "Valid previous footprint", 2420, -960, previous_depth['Alpha'], 0.9999)
    accept = math_op('MULTIPLY', "Valid reprojected depth", 3080, -700, accept_depth, coverage)
    accept = math_op('MULTIPLY', "Both frames valid", 3300, -700, accept, new_depth['Alpha'])
    enabled = math_op('LESS_THAN', "Reset not requested", 3300, -960, source['Reset History'], 0.5)
    accept = math_op('MULTIPLY', "Use previous history", 3520, -700, accept, enabled)
    weight = math_op('MULTIPLY', "Effective history weight", 3740, -700, accept, source['History Weight'])

    # The Steps morphology uses a square neighborhood. Keep RGB independent, and
    # preserve negative/HDR samples by leaving all intermediate math unclamped.
    history = separate_color(previous, "Reprojected RGBA", 1100, 0)
    clipped = node('CompositorNodeCombineColor', "Neighborhood-clipped color", 1980, 0)
    for i, channel in enumerate(('Red', 'Green', 'Blue')):
        y = 750 - 370 * i
        limits = []
        for size, label, offset in ((-1, 'Minimum', 0), (1, 'Maximum', -175)):
            bound = node('CompositorNodeDilateErode', channel + ' ' + label, 1320, y + offset)
            bound.inputs['Type'].default_value = 'Steps'
            bound.inputs['Size'].default_value = size
            connect(current[channel], bound.inputs['Mask'])
            limits.append(bound.outputs['Mask'])
        floor = math_op('MAXIMUM', channel + " lower bound", 1540, y, history[channel], limits[0])
        ceil = math_op('MINIMUM', channel + " upper bound", 1760, y, floor, limits[1])
        connect(ceil, clipped.inputs[channel])

    history = mix_color(source['Color Clamp'], previous, clipped.outputs['Image'], "Color clamp strength", 2200, 0)
    resolved = mix_color(weight, source['Image'], history, "Temporal resolve", 3960, 0)
    alpha = node('CompositorNodeSetAlpha', "Keep current alpha", 4180, 0)
    alpha.inputs['Type'].default_value = 'Replace Alpha'
    connect(resolved, alpha.inputs['Image'])
    connect(current['Alpha'], alpha.inputs['Alpha'])
    write_color = history_node('Set', 'taa_color', "Write resolved color history", 4400, 0)
    connect(alpha.outputs['Image'], write_color.inputs['Value'])
    output = node('NodeGroupOutput', "Resolved frame", 4620, 0)
    connect(write_color.outputs['Value'], output.inputs['Image'])

    tree.asset_mark()
    tree.asset_data.catalog_id = CATALOG_ID
    tree.asset_data.description = "Reproject and blend previous frames inside a scene compositor effect"
    return tree


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    bpy.data.libraries.write(str(args.output.resolve()), {create_taa_group()}, fake_user=True)


if __name__ == '__main__':
    main()
