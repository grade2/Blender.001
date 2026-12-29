# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Export the appendable Endfield auto-exposure group with a Frame Buffer build."""

import argparse
from pathlib import Path
import sys

import bpy


GROUP_NAME = "Endfield Delayed Auto Exposure"
CHANNELS = ('Red', 'Green', 'Blue')


def create_group():
    tree = bpy.data.node_groups.new(GROUP_NAME, 'CompositorNodeTree')
    tree.description = "16-bin HDR metering and delayed exposure adaptation"

    def socket(name, kind, description, default=None, *, output=False, limits=None):
        item = tree.interface.new_socket(name=name, in_out='OUTPUT' if output else 'INPUT',
                                         socket_type='NodeSocket' + kind)
        item.description = description
        if default is not None:
            item.default_value = default
        if limits is not None:
            item.min_value, item.max_value = limits

    socket('Image', 'Color', 'Scene-linear image with adapted RGB and unchanged alpha', output=True)
    socket('Exposure Multiplier', 'Float', 'Multiplier applied this frame', output=True)
    socket('Target Multiplier', 'Float', 'Target measured from the current frame before the delay', output=True)
    socket('Image', 'Color', 'Unexposed scene-linear HDR image')
    controls = (
        ('Delta Time', 1 / 24, (0, 10), 'Seconds per evaluated frame; set to 1 / effective FPS'),
        ('Speed Up', 3, (0, 100), 'Rate of increasing exposure (1 / seconds)'),
        ('Speed Down', 1, (0, 100), 'Rate of decreasing exposure (1 / seconds)'),
        ('Compensation', 0, (-16, 16), 'Target multiplier offset in stops'),
        ('Low Percentile', 0.1, (0, 1), 'Discard histogram mass below this fraction'),
        ('High Percentile', 0.9, (0, 1), 'Discard histogram mass above this fraction'),
        ('Histogram Min EV', -8, (-24, 24), 'Lower edge of the 16-bin histogram'),
        ('Histogram Max EV', 4, (-24, 24), 'Upper edge of the 16-bin histogram'),
        ('Meter Min EV', -8, (-24, 24), 'Lower bound of each bin EV before weighting'),
        ('Meter Max EV', 4, (-24, 24), 'Upper bound of each bin EV before weighting'),
        ('Min Exposure EV', -8, (-24, 24), 'Lower bound of multiplier in stops'),
        ('Max Exposure EV', 8, (-24, 24), 'Upper bound of multiplier in stops'),
    )
    for name, default, limits, description in controls:
        socket(name, 'Float', description, default, limits=limits)
    socket('Delay Frames', 'Int', 'Number of consecutive frames before a target is applied', 4, limits=(1, 4))
    socket('Reset History', 'Bool', 'Emit unity gain and flush queued targets', False)

    def connect(value, target):
        if isinstance(value, bpy.types.NodeSocket):
            tree.links.new(value, target)
        else:
            target.default_value = value

    def node(kind, label, x, y):
        n = tree.nodes.new(kind)
        n.label = label
        n.location = (225 * x, 170 * y)
        n.width = 190
        n.select = False
        return n

    def op(operation, label, x, y, *args):
        n = node('ShaderNodeMath', label, x, y)
        for value, target in zip(args, n.inputs):
            connect(value, target)
        n.operation = operation
        n.hide = True
        return n.outputs[0]

    def clamp(v, low, high, label, x, y):
        return op('MINIMUM', label, x + 1, y, op('MAXIMUM', 'Lower bound', x, y, v, low), high)

    def separate(value, label, x, y):
        n = node('CompositorNodeSeparateColor', label, x, y)
        connect(value, n.inputs['Image'])
        return n.outputs

    def combine(label, x, y, **values):
        n = node('CompositorNodeCombineColor', label, x, y)
        for key, value in values.items():
            connect(value, n.inputs[key])
        return n.outputs['Image']

    def history(kind, name, label, x, y):
        n = node('CompositorNode' + kind + 'FrameBuffer', label, x, y)
        n.data_type = 'RGBA'
        n.buffer_name = 'endfield_exposure_' + name
        return n

    src = node('NodeGroupInput', 'Scene-linear image and settings', 0, 1).outputs
    rgb = separate(src['Image'], 'Source RGBA', 1, 1)
    # Use explicit coefficients so this math does not depend on the OCIO configuration.
    terms = [op('MULTIPLY', channel + ' luminance', 2, -2 - i, rgb[channel], coefficient)
             for i, (channel, coefficient) in enumerate(zip(CHANNELS, (0.2126, 0.7152, 0.0722)))]
    y = op('ADD', 'Luminance', 4, -3, op('ADD', 'Red + green', 3, -3, *terms[:2]), terms[2])
    ev = op('LOGARITHM', 'Log2 luminance', 6, -3, op('MAXIMUM', 'Positive luminance', 5, -3, y, 1e-12), 2)
    hist_min = src['Histogram Min EV']
    span = op('SUBTRACT', 'Histogram span', 3, -6, src['Histogram Max EV'], hist_min)
    span = op('MAXIMUM', 'Positive span', 4, -6, span, 1e-5)
    width = op('MULTIPLY', 'Bin width', 5, -6, span, 1 / 16)
    index = op('SUBTRACT', 'EV above lower edge', 7, -3, ev, hist_min)
    index = op('DIVIDE', 'EV in bin units', 8, -3, index, width)
    index = clamp(op('FLOOR', 'Bin index', 9, -3, index), 0, 15, 'Clamped bin index', 10, -3)

    lo = clamp(src['Low Percentile'], 0, 1, 'Low percentile', 8, 1)
    hi = clamp(src['High Percentile'], lo, 1, 'High percentile', 10, 1)
    meter_min = src['Meter Min EV']
    meter_max = op('MAXIMUM', 'Meter upper bound', 10, 2, meter_min, src['Meter Max EV'])
    prefix = 0
    metered = 0
    # The fractions sum to 1. This is the native full-mass denominator, not the
    # retained percentile interval's mass. For a nonempty image the counts cancel.
    for i in range(16):
        row = -7 - 2 * i
        mass = op('COMPARE', f'Bin {i}: mask', 12, row, index, i, 0.1)
        packed = combine(f'Bin {i}: pack mask', 13, row, Red=mass, Alpha=1)
        reduction = node('CompositorNodeLevels', f'Bin {i}: fraction of frame', 14, row)
        connect(packed, reduction.inputs['Image'])
        reduction.inputs['Channel'].default_value = 'Red'
        next_prefix = op('ADD', f'Bin {i}: end of interval', 15, row, prefix, reduction.outputs['Mean'])
        start = op('MAXIMUM', 'Clip interval start', 16, row, prefix, lo)
        end = op('MINIMUM', 'Clip interval end', 16, row - 0.5, next_prefix, hi)
        overlap = op('SUBTRACT', 'Retained interval', 17, row, end, start)
        retained = op('MAXIMUM', 'Retained mass', 18, row, overlap, 0)
        ev_offset = op('MULTIPLY', 'Bin offset in stops', 16, row - 1, width, i)
        edge = op('ADD', 'Lower bin edge', 17, row - 1, hist_min, ev_offset)
        edge = clamp(edge, meter_min, meter_max, 'Clamped bin EV', 18, row - 1)
        weighted = op('MULTIPLY', 'Bin EV contribution', 20, row, edge, retained)
        metered = op('ADD', 'Accumulated EV', 21, row, metered, weighted)
        prefix = next_prefix

    meter = clamp(op('POWER', 'Metered linear luminance', 22, -6, 2, metered),
                  0.01, 8, 'Native luminance limits', 23, -6)
    base_gain = op('DIVIDE', 'Middle gray / luminance', 25, -6, 0.18, meter)
    bias = op('POWER', 'Compensation multiplier', 25, -7, 2, src['Compensation'])
    target = op('MULTIPLY', 'Compensated target', 26, -6, base_gain, bias)
    min_gain = op('POWER', 'Minimum multiplier', 26, -7, 2, src['Min Exposure EV'])
    max_gain = op('POWER', 'Maximum multiplier', 26, -8, 2, src['Max Exposure EV'])
    max_gain = op('MAXIMUM', 'Ordered upper bound', 27, -8, min_gain, max_gain)
    target = clamp(target, min_gain, max_gain, 'Current metered target', 27, -6)

    # Positive target multipliers leave zero available as an empty queue slot.
    read_queue = history('Read', 'queue', 'Read targets t-1 through t-4', 23, 6)
    queue = separate(read_queue.outputs['Value'], 'Previous target queue', 24, 6)
    delay = clamp(src['Delay Frames'], 1, 4, 'Delay in frames', 25, 8)
    delayed = 0
    for i, channel in enumerate((*CHANNELS, 'Alpha'), 1):
        match = op('COMPARE', f'Select t-{i}', 27, 8 - i, delay, i, 0.1)
        delayed = op('MULTIPLY_ADD', f'Target from slot {i}', 28, 8 - i, queue[channel], match, delayed)

    not_reset = op('LESS_THAN', 'Reset not requested', 25, 3, src['Reset History'], 0.5)
    shifted = [op('MULTIPLY', f'Shift t-{i} or clear', 30, 7 - i, queue[channel], not_reset)
               for i, channel in enumerate(CHANNELS, 1)]
    payload = combine('Target queue: newest to oldest', 31, 7,
                      Red=target, Green=shifted[0], Blue=shifted[1], Alpha=shifted[2])
    write_queue = history('Set', 'queue', 'Enqueue current metered target', 32, 7)
    connect(payload, write_queue.inputs['Value'])
    written_queue = separate(write_queue.outputs['Value'], 'Written target queue', 33, 7)

    read_gain = history('Read', 'state', 'Read previous applied gain', 22, 1)
    previous = separate(read_gain.outputs['Value'], 'Previous applied gain', 23, 1)
    ready = op('GREATER_THAN', 'Delayed target exists', 24, 2, delayed, 0)
    valid = op('MULTIPLY', 'Use history', 25, 2, ready, not_reset)
    previous_gain = op('MAXIMUM', 'Nonnegative previous gain', 24, -1, previous['Green'], 0)
    delta = op('SUBTRACT', 'Delayed target minus previous gain', 24, 0, delayed, previous_gain)
    rising = op('GREATER_THAN', 'Exposure increasing', 25, 0, delta, 0)
    speed_diff = op('SUBTRACT', 'Rate difference', 25, -2, src['Speed Up'], src['Speed Down'])
    speed = op('MULTIPLY_ADD', 'Directional rate', 26, 0, rising, speed_diff, src['Speed Down'])
    step = op('MULTIPLY', 'Rate times seconds', 27, 0, speed, src['Delta Time'])
    step = clamp(step, 0, 1, 'Saturated adaptation step', 28, 0)
    gain = op('MULTIPLY_ADD', 'Adapted multiplier', 30, 0, delta, step, previous_gain)
    diff = op('SUBTRACT', 'Difference from unity', 31, 0, gain, 1)
    gain = op('MULTIPLY_ADD', 'Use unity on first frame or reset', 32, 0, valid, diff, 1)

    state = combine('Next state: current target and applied gain', 34, 0,
                    Red=written_queue['Red'], Green=gain, Alpha=1)
    write = history('Set', 'state', 'Write applied gain', 35, 0)
    connect(state, write.inputs['Value'])
    # Read the pass-through of the write so Image alone also evaluates the state transition.
    state = separate(write.outputs['Value'], 'Written state', 36, 0)
    exposed = {c: op('MULTIPLY', 'Expose ' + c, 37, -i, rgb[c], state['Green'])
               for i, c in enumerate(CHANNELS)}
    image = combine('Exposed RGB, original alpha', 38, 0, **exposed, Alpha=rgb['Alpha'])
    output = node('NodeGroupOutput', 'Exposed frame', 39, 0).inputs
    for name, value in (('Image', image), ('Exposure Multiplier', state['Green']),
                        ('Target Multiplier', state['Red'])):
        connect(value, output[name])

    tree.asset_mark()
    tree.asset_data.description = 'Percentile HDR metering with delayed, directional exposure adaptation'
    return tree


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
    bpy.data.libraries.write(str(args.output.resolve()), {create_group()}, fake_user=True)


if __name__ == '__main__':
    main()
