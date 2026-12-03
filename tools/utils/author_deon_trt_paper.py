# SPDX-FileCopyrightText: 2026 Blender Authors
# SPDX-License-Identifier: GPL-2.0-or-later

"""Build the TRT term of A new hair BCSDF for real-time rendering (d'Eon, 2024).

Run with Blender --background --python this_file.py -- output.blend.
"""

from collections import defaultdict
from math import pi, sqrt, tau
from pathlib import Path
import sys

import bpy


PAPER = ('https://media.githubusercontent.com/media/NVIDIA-RTX/RTXCR/'
         'd4130b211962b677b93e589cc6b3347999333a5b/docs/elliptic_hair.pdf')


class Graph:
    def __init__(self, name, inputs, outputs):
        self.tree = bpy.data.node_groups.new(name, 'ShaderNodeTree')
        self.depth = {}
        self.rows = defaultdict(int)
        for name, kind, default, description in inputs:
            item = self.tree.interface.new_socket(name=name, in_out='INPUT', socket_type='NodeSocket' + kind)
            item.default_value = default
            item.description = description
        for name, description in outputs:
            self.tree.interface.new_socket(name=name, in_out='OUTPUT', socket_type='NodeSocketFloat').description = description
        self.inputs = self.node('NodeGroupInput', 'Inputs', []).outputs
        self.output_names = [name for name, _ in outputs]

    def node(self, kind, label, sources):
        depth = 1 + max((self.depth[s.node] for s in sources if isinstance(s, bpy.types.NodeSocket)), default=-1)
        n = self.tree.nodes.new(kind)
        n.label = label
        n.location = (depth * 210, -self.rows[depth] * 155)
        self.rows[depth] += 1
        self.depth[n] = depth
        return n

    def assign(self, target, source):
        if isinstance(source, bpy.types.NodeSocket):
            self.tree.links.new(source, target)
        else:
            target.default_value = source

    def math(self, op, *sources, label=''):
        n = self.node('ShaderNodeMath', label, sources)
        n.operation = op
        for dst, src in zip(n.inputs, sources):
            self.assign(dst, src)
        return n.outputs[0]

    def vec(self, op, *sources):
        n = self.node('ShaderNodeVectorMath', '', sources)
        n.operation = op
        for i, src in enumerate(sources):
            self.assign(n.inputs[3 if op == 'SCALE' and i == 1 else i], src)
        return n.outputs['Value' if op == 'DOT_PRODUCT' else 'Vector']

    def group(self, tree, *sources, label=''):
        n = self.node('ShaderNodeGroup', label, sources)
        n.node_tree = tree
        for dst, src in zip(n.inputs, sources):
            self.assign(dst, src)
        return n.outputs

    def finish(self, *sources):
        n = self.node('NodeGroupOutput', 'Outputs', sources)
        for name, src in zip(self.output_names, sources, strict=True):
            self.assign(n.inputs[name], src)
        return self.tree


def scalar(name, default=0.0, description=''):
    return name, 'Float', default, description


def gaussian():
    g = Graph('TRT / Gaussian', [scalar('X'), scalar('Sigma', 1)], [('G', 'Normalized Gaussian density')])
    m = g.math
    sigma = m('MAXIMUM', g.inputs['Sigma'], 1e-6)
    z = m('DIVIDE', g.inputs['X'], sigma)
    return g.finish(m('DIVIDE', m('EXPONENT', m('MULTIPLY', -0.5, m('MULTIPLY', z, z))),
                      m('MULTIPLY', sqrt(tau), sigma)))


def wrapped(gaussian_group):
    g = Graph('TRT / Wrapped Gaussian', [scalar('X'), scalar('Sigma', 1)], [('G', 'Periodic Gaussian density')])
    m = g.math
    x, sigma = g.inputs['X'], g.inputs['Sigma']
    # Sum periodic images. The outer group bounds alpha to 1, so sigma stays below 3.2 radians.
    terms = [g.group(gaussian_group, m('ADD', x, i * tau) if i else x, sigma,
                     label=f'Image {i:+d}')['G'] for i in range(-4, 5)]
    while len(terms) > 1:
        terms = [m('ADD', *terms[i:i + 2]) if i + 1 < len(terms) else terms[i]
                 for i in range(0, len(terms), 2)]
    return g.finish(terms[0])


def azimuthal(wrapped_group):
    g = Graph('TRT / Three-Gaussian Fit', [scalar('Abs Theta I'), scalar('Phi'), scalar('Roughness', 0.06)],
              [('N', 'Azimuthal TRT, Equation 21')])
    m = g.math
    t, phi, alpha = (g.inputs[k] for k in ('Abs Theta I', 'Phi', 'Roughness'))
    # Keep the inactive low branch in its fitted domain before mixing.
    lo = m('MINIMUM', t, 0.525)
    lo2 = m('MULTIPLY', lo, lo)
    t2 = m('MULTIPLY', t, t)
    a = m('LESS_THAN', t, 0.525)
    b = m('LESS_THAN', t, 1.1)

    def fit(low, middle, high, name):
        def select(mask, yes, no):
            return m('MULTIPLY_ADD', mask, m('SUBTRACT', yes, no), no)
        return m('ADD', select(a, low, select(b, middle, high)), 0, label=name)

    def quadratic(c, b, a):
        return m('MULTIPLY_ADD', a, t2, m('MULTIPLY_ADD', b, t, c))

    p1 = fit(m('SUBTRACT', m('COSINE', lo), 0.733), m('MAXIMUM', 0, quadratic(0.00493, .579, -.775)), 0, 'p1')
    w1 = fit(m('ADD', m('MULTIPLY_ADD', -0.000111, m('MULTIPLY_ADD', -0.1031, lo, lo2), .00024),
               m('POWER', lo, 15.7265)), quadratic(.00108, -.0014, .0003937), 0, 'w1')
    w2 = fit(m('MULTIPLY', .000323, m('MULTIPLY_ADD',
                 m('SUBTRACT', lo, m('POWER', m('MULTIPLY', 1.80972, lo), 16.7669)), m('TANGENT', lo), .992)),
             m('MULTIPLY_ADD', .00219, t, -.00119),
             m('MULTIPLY_ADD', -.00053124, m('POWER', t, 5), m('MULTIPLY_ADD', .00139, m('POWER', t, 3), .000239)), 'w2')
    v1 = fit(m('MULTIPLY_ADD', .00043, m('COSINE', m('MULTIPLY', 5.41149, lo)), .006),
             quadratic(.0391, -.0888, .0581), 1, 'v1')
    v2 = fit(m('MULTIPLY', .0181, m('TANGENT', m('COSINE', m('MULTIPLY', 2.121, lo)))),
             quadratic(.384, -1.14, .942), quadratic(-1.86, 2.73, -.7437), 'v2')
    width = m('DIVIDE', alpha, .06)
    s1 = m('MULTIPLY', width, m('SQRT', m('MAXIMUM', 0, v1)))
    s2 = m('MULTIPLY', width, m('SQRT', m('MAXIMUM', 0, v2)))
    left = g.group(wrapped_group, m('SUBTRACT', phi, p1), s1, label='Shifted -p1')['G']
    right = g.group(wrapped_group, m('ADD', phi, p1), s1, label='Shifted +p1')['G']
    center = g.group(wrapped_group, phi, s2, label='Centered')['G']
    return g.finish(m('MULTIPLY', 200 / pi,
                      m('MULTIPLY_ADD', w1, m('ADD', left, right), m('MULTIPLY', w2, center))))


def build():
    gaussian_group = gaussian()
    azimuthal_group = azimuthal(wrapped(gaussian_group))
    g = Graph("d'Eon 2024 TRT", [
        ('Strand Tangent', 'Vector', (0, 1, 0), 'Root-to-tip fiber direction, in the same space as light and view.'),
        ('Light Direction', 'Vector', (0, 0, 1), 'Direction from the strand toward the light.'),
        ('View Direction', 'Vector', (0, 0, 1), 'Direction from the strand toward the viewer.'),
        scalar('Roughness', .06, 'Beckmann alpha, not a GGX perceptual roughness. Positive, clamped to [0.001, 1].'),
        scalar('Longitudinal Shift', 0, 'TRT lobe center shift in radians; zero is the untilted fit.'),
    ], [('TRT', 'M times N divided by cos squared theta d; no tint or incident cosine.'),
        ('Azimuthal', 'Three wrapped Gaussian azimuthal fit, N_TRT.'),
        ('Longitudinal', 'Normalized longitudinal Gaussian, M_TRT.')])
    m, v = g.math, g.vec
    u, wi, wo = (v('NORMALIZE', g.inputs[name]) for name in ('Strand Tangent', 'Light Direction', 'View Direction'))

    def clamp_dot(x):
        return m('MINIMUM', 1, m('MAXIMUM', -1, x))

    def angle(direction):
        dot = clamp_dot(v('DOT_PRODUCT', u, direction))
        projection = v('NORMALIZE', v('SUBTRACT', direction, v('SCALE', u, dot)))
        return m('ARCSINE', dot), projection

    ti, ip = angle(wi)
    to, op = angle(wo)
    phi = m('ARCCOSINE', clamp_dot(v('DOT_PRODUCT', ip, op)), label='Relative azimuth')
    h = m('MULTIPLY', .5, m('ADD', ti, to))
    d = m('MULTIPLY', .5, m('SUBTRACT', to, ti))
    alpha = m('MINIMUM', 1, m('MAXIMUM', .001, g.inputs['Roughness']))
    ti_abs = m('ABSOLUTE', ti)
    n = g.group(azimuthal_group, ti_abs, phi, alpha, label='Equations 21-27')['N']
    sigma = m('MULTIPLY', .5, m('MULTIPLY', alpha, m('ADD', 2, m('POWER', ti_abs, 1.5))))
    long = g.group(gaussian_group, m('SUBTRACT', h, g.inputs['Longitudinal Shift']), sigma, label='Equations 28-32')['G']
    c = m('COSINE', d)
    result = m('DIVIDE', m('MULTIPLY', n, long), m('MAXIMUM', 1e-6, m('MULTIPLY', c, c)), label='Equation 8: TRT term')
    tree = g.finish(result, n, long)
    tree['paper_url'] = PAPER
    tree.description = 'd’Eon 2024 TRT, using the paper fit coordinate and wrapped Gaussian sum'
    tree.asset_mark()
    tree.asset_data.author = "Based on Eugene d'Eon (2024)"
    tree.asset_data.description = 'TRT only. No color, absorption, incident cosine, or other scattering lobes.'
    tree.asset_data.tags.new('Hair')
    return tree


if __name__ == '__main__':
    output_path = Path(sys.argv[sys.argv.index('--') + 1]).resolve()
    bpy.data.libraries.write(str(output_path), {build()}, fake_user=True, compress=True)
