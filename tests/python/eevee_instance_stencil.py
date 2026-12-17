# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Check EEVEE Instance Output stencil writes and alpha-blended tests.

Run with --background --factory-startup --python-exit-code 1 --python <this script>.
"""

from pathlib import Path
import tempfile

import bpy


SIZE = 96
HAIR = (0.0, 0.0, 1.0)
EYE = (0.0, 1.0, 0.0)
BLOCKER = (1.0, 1.0, 0.0)
OVERLAY = (1.0, 0.0, 0.0)


def emission(tree, rgb):
    node = tree.nodes.new('ShaderNodeEmission')
    node.inputs['Color'].default_value = (*rgb, 1.0)
    return node.outputs[0]


def make_quad(scene, name, left, right, z, rgb):
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([(left, -1, z), (right, -1, z), (right, 1, z), (left, 1, z)], [], [(0, 1, 2, 3)])
    mesh.update()
    scene.collection.objects.link(bpy.data.objects.new(name, mesh))
    material = bpy.data.materials.new(name)
    mesh.materials.append(material)
    tree = material.node_tree
    tree.nodes.clear()
    output = tree.nodes.new('ShaderNodeOutputMaterial')
    tree.links.new(emission(tree, rgb), output.inputs['Surface'])
    return tree


def make_zone(tree, surface):
    zone_input = tree.nodes.new('ShaderNodeInstanceOutputInput')
    zone_output = tree.nodes.new('ShaderNodeInstanceOutputOutput')
    assert zone_input.pair_with_output(zone_output)
    # Leave Position unlinked to reuse the native geometry.
    tree.links.new(surface, zone_output.inputs['Surface'])
    count = zone_input.inputs['Count']
    count.default_value = 1
    return zone_output, count


def make_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.engine = 'BLENDER_EEVEE'
    scene.eevee.taa_render_samples = 4
    scene.eevee.use_raytracing = False
    scene.render.resolution_x = scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'OPEN_EXR'
    scene.render.image_settings.color_mode = 'RGBA'
    scene.render.image_settings.color_depth = '32'
    camera = bpy.data.cameras.new('Camera')
    camera.type = 'ORTHO'
    camera.ortho_scale = 4.0
    scene.camera = bpy.data.objects.new(camera.name, camera)
    scene.collection.objects.link(scene.camera)

    # Four equal strips, left to right: hair alone, hair over eye, blocker over both, exposed eye.
    hair = make_quad(scene, 'Hair', -2, 1, -3, HAIR)
    eye = make_quad(scene, 'Eye', -1, 2, -4, EYE)
    make_quad(scene, 'Blocker', 0, 1, -2, BLOCKER)
    writer, write_count = make_zone(hair, emission(hair, (1.0, 1.0, 1.0)))
    # A different color from the native eye makes accidental double shading visible.
    mix = eye.nodes.new('ShaderNodeMixShader')
    mix.inputs[0].default_value = 0.5
    eye.links.new(eye.nodes.new('ShaderNodeBsdfTransparent').outputs[0], mix.inputs[1])
    eye.links.new(emission(eye, OVERLAY), mix.inputs[2])
    tester, test_count = make_zone(eye, mix.outputs[0])
    return scene, writer, write_count, tester, test_count


def check_properties(writer, tester):
    assert writer.stencil_mode == 'NONE' and writer.stencil_reference == 1
    prop = writer.bl_rna.properties['stencil_reference']
    assert (prop.hard_min, prop.hard_max) == (1, 255)
    writer.stencil_mode = 'WRITE'
    writer.stencil_reference = 255
    writer.transparency_order = 'BEFORE_ORIGINAL'
    writer.use_back_faces_only = True
    writer.use_smooth_normals = False
    assert writer.stencil_mode == 'WRITE' and writer.stencil_reference == 255
    for mode in ('TEST', 'NONE', 'WRITE'):
        writer.stencil_mode = mode
        assert writer.stencil_mode == mode and writer.stencil_reference == 255
        assert writer.transparency_order == 'BEFORE_ORIGINAL'
        assert writer.use_back_faces_only and not writer.use_smooth_normals
    writer.transparency_order = 'AUTO'
    writer.use_back_faces_only = False
    writer.use_smooth_normals = True
    assert tester.stencil_mode == 'NONE' and tester.stencil_reference == 1
    tester.stencil_mode = 'TEST'
    tester.stencil_reference = 255


def check_render(scene, filepath, label, covered):
    scene.render.filepath = str(filepath)
    assert bpy.ops.render.render(write_still=True) == {'FINISHED'}
    image = bpy.data.images.load(str(filepath))
    try:
        assert tuple(image.size) == (SIZE, SIZE) and image.channels == 4
        samples = []
        for x in range(SIZE // 8, SIZE, SIZE // 4):
            offset = 4 * ((SIZE // 2) * SIZE + x)
            samples.append(tuple(image.pixels[offset:offset + 4]))
    finally:
        bpy.data.images.remove(image)
    print(f'{label}: {samples}', flush=True)
    for strip, rgb in enumerate((HAIR, covered, BLOCKER, EYE)):
        actual = samples[strip]
        assert all(abs(a - b) < 0.02 for a, b in zip(actual, (*rgb, 1.0))), (label, strip, actual, rgb)


def main():
    scene, writer, write_count, tester, test_count = make_scene()
    check_properties(writer, tester)
    with tempfile.TemporaryDirectory() as directory:
        filepath = Path(directory) / 'instance_stencil.exr'
        # Red at half opacity over blue, despite the eye being behind the hair.
        check_render(scene, filepath, 'Matching references', (0.5, 0.0, 0.5))
        tester.stencil_reference = 127  # Differ only in the high bit.
        check_render(scene, filepath, 'Mismatched references', HAIR)
        tester.stencil_reference = 255
        write_count.default_value = 0
        check_render(scene, filepath, 'Write Count = 0', HAIR)
        write_count.default_value = 1
        test_count.default_value = 0
        check_render(scene, filepath, 'Test Count = 0', HAIR)
        test_count.default_value = 1
        check_render(scene, filepath, 'Counts restored', (0.5, 0.0, 0.5))


if __name__ == '__main__':
    main()
