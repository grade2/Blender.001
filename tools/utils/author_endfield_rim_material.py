# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

"""Author the appendable EEVEE material version of the Endfield rim effect."""

from pathlib import Path
import sys

import bpy


NAME = 'Endfield Character Rim Light'


def build():
    tree = bpy.data.node_groups.new(NAME, 'ShaderNodeTree')
    tree.description = 'Endfield silhouette shaping driven by each EEVEE scene light'
    tree.asset_mark()
    tree.asset_data.description = 'Add Rim Shader to the existing Surface with Add Shader. EEVEE only.'

    def socket(name, kind, description, default=None, limits=None, hide=False):
        item = tree.interface.new_socket(name=name, in_out='INPUT', socket_type='NodeSocket' + kind)
        item.description = description
        if default is not None:
            item.default_value = default
        if limits:
            item.min_value, item.max_value = limits
        item.hide_value = hide

    tree.interface.new_socket(name='Rim Shader', in_out='OUTPUT', socket_type='NodeSocketShader')
    socket('Width', 'Float', 'Width of the silhouette falloff', 0.5, (0, 1))
    socket('Strength', 'Float', 'Multiplier for the rim light', 1, (0, 100))
    socket('Tint', 'Color', 'Multiplier for the scene light color', (1, 1, 1, 1))
    socket('Normal', 'Vector', 'Optional world-space normal; zero uses the shading normal', hide=True)
    socket('Radial Direction', 'Vector', 'Optional world-space direction from the character center', hide=True)
    socket('Mask Limit', 'Float', 'Upper bound for the radial mask', 1, (0, 1))
    socket('Diffuse Color', 'Color', 'Color used for optional diffuse tinting', (0.25, 0.25, 0.25, 1))
    socket('Diffuse Tint Weight', 'Float', 'Blend between neutral and diffuse tint', 0, (0, 1))

    def make(kind, label, x, y):
        node = tree.nodes.new(kind)
        node.label = label
        node.location = (x * 195, y)
        return node

    def put(dest, value):
        if isinstance(value, bpy.types.NodeSocket):
            tree.links.new(value, dest)
        else:
            dest.default_value = value

    def op(operation, label, x, y, *args, clamp=False):
        node = make('ShaderNodeMath', label, x, y)
        node.operation = operation
        node.use_clamp = clamp
        for dest, val in zip(node.inputs, args):
            put(dest, val)
        return node.outputs[0]

    def vec(operation, label, x, y, a, b=None):
        node = make('ShaderNodeVectorMath', label, x, y)
        node.operation = operation
        put(node.inputs[0], a)
        if b is not None:
            put(node.inputs['Scale'] if operation == 'SCALE' else node.inputs[1], b)
        return node.outputs['Value' if operation in {'DOT_PRODUCT', 'LENGTH'} else 'Vector']

    inputs = make('NodeGroupInput', '', 0, 300).outputs
    geom = make('ShaderNodeNewGeometry', 'World normal and view direction', 0, -80).outputs
    evaluation = make('ShaderNodeLightEvaluation', 'Current light direction and mask', 0, -520).outputs
    info = make('ShaderNodeLightInfo', 'Current light color and power', 0, -800).outputs
    normal_length = vec('LENGTH', 'Is a normal supplied?', 1, 850, inputs['Normal'])
    default_normal = op('LESS_THAN', 'Use shading normal for zero', 2, 850, normal_length, 1e-6)
    fallback = vec('SCALE', 'Default normal', 3, 850, geom['Normal'], default_normal)
    normal = vec('ADD', 'Effective world-space normal', 4, 850, inputs['Normal'], fallback)
    normal = vec('NORMALIZE', 'Normalize N', 5, 850, normal)
    view = vec('NORMALIZE', 'Normalize V', 1, -100, geom['Incoming'])
    facing = vec('DOT_PRODUCT', 'N dot V', 6, 850, normal, view)
    facing = op('ABSOLUTE', 'Absolute facing', 7, 850, facing)
    edge = op('SUBTRACT', '1 - abs(N dot V)', 8, 850, 1.0, facing, clamp=True)
    low = op('MULTIPLY_ADD', '0.8 - 0.6 x Width', 9, 650, -0.6, inputs['Width'], 0.8)
    high = op('MULTIPLY_ADD', '0.9 - 0.4 x Width', 9, 410, -0.4, inputs['Width'], 0.9)
    curve = make('ShaderNodeMapRange', 'Original Endfield edge curve', 10, 850)
    curve.interpolation_type = 'SMOOTHSTEP'
    for key, val in [('Value', edge), ('From Min', low), ('From Max', high)]:
        put(curve.inputs[key], val)

    # The compositor's authored rim axis is replaced by the current light projected into view.
    lv = vec('DOT_PRODUCT', 'L dot V', 2, -120, evaluation['Direction'], view)
    axial = vec('SCALE', 'View-axis component', 3, -120, view, lv)
    side = vec('SUBTRACT', 'Light projected into the view plane', 4, -120, evaluation['Direction'], axial)
    side_length = vec('LENGTH', 'Projected light length', 5, -380, side)
    inv_length = op('DIVIDE', 'Normalize away from axial singularity', 7, -380, 1.0,
                    op('MAXIMUM', 'Axial fade floor', 6, -380, side_length, 0.001))
    axis = vec('SCALE', 'Rim axis', 8, -120, side, inv_length)
    direction = vec('DOT_PRODUCT', 'N dot rim axis', 9, -120, normal, axis)
    direction = op('MAXIMUM', 'Lit side only', 10, -120, direction, 0.0, clamp=True)
    radial = vec('NORMALIZE', 'Optional character radial direction', 6, -680, inputs['Radial Direction'])
    radial = vec('DOT_PRODUCT', 'Radial dot rim axis', 9, -430, radial, axis)
    radial = op('ADD', 'Radial falloff', 10, -430, 1.0, radial, clamp=True)
    radial = op('MINIMUM', 'Limit radial mask', 11, -430, radial, inputs['Mask Limit'])
    factor = curve.outputs['Result']
    for x, (label, value) in enumerate([('Direction', direction), ('Radial', radial),
                                       ('Light attenuation', evaluation['Mask']),
                                       ('Light power', info['Power']), ('Strength', inputs['Strength'])], 12):
        factor = op('MULTIPLY', label, x, 600, factor, value)

    base = (0.25, 0.25, 0.25)
    tint = vec('SUBTRACT', 'Diffuse minus neutral', 8, -800, inputs['Diffuse Color'], base)
    tint = vec('SCALE', 'Diffuse tint weight', 9, -800, tint, inputs['Diffuse Tint Weight'])
    tint = vec('ADD', 'Diffuse tint', 10, -800, tint, base)
    tint = vec('MULTIPLY', 'Artist tint', 11, -800, tint, inputs['Tint'])
    color = vec('MULTIPLY', 'Tinted scene light', 12, -800, tint, info['Color'])
    result = vec('SCALE', 'Per-light rim RGB', 17, 220, color, factor)
    accumulate = make('ShaderNodeLightAccumulation', 'Accumulate rim as glossy light', 18, 220)
    tree.links.new(result, accumulate.inputs['Glossy Light'])
    output = make('NodeGroupOutput', '', 19, 220)
    tree.links.new(accumulate.outputs['Shader'], output.inputs['Rim Shader'])
    return tree


if __name__ == '__main__':
    destination = Path(sys.argv[sys.argv.index('--') + 1]).resolve()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    build()
    bpy.context.preferences.filepaths.save_version = 0
    bpy.ops.wm.save_as_mainfile(filepath=str(destination))
