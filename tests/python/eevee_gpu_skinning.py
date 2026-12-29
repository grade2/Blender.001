# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Compare EEVEE GPU armature skinning with the CPU armature result."""

import bpy
import gpu
import numpy as np


SIZE = 192
EPSILON = 1.0e-5


def make_material():
    material = bpy.data.materials.new("GPU Skinning Emission")
    material.use_nodes = True
    tree = material.node_tree
    tree.nodes.clear()
    emission = tree.nodes.new("ShaderNodeEmission")
    emission.inputs["Color"].default_value = (0.85, 0.85, 0.85, 1.0)
    emission.inputs["Strength"].default_value = 1.0
    uv = tree.nodes.new("ShaderNodeUVMap")
    uv.uv_map = "UVMap"
    tree.links.new(uv.outputs["UV"], emission.inputs["Color"])
    output = tree.nodes.new("ShaderNodeOutputMaterial")
    tree.links.new(emission.outputs[0], output.inputs["Surface"])
    return material


def make_mesh():
    columns, rows = 9, 9
    vertices = [
        (x / (columns - 1) * 2.0 - 1.0, y / (rows - 1) * 2.0 - 1.0, 0.0)
        for y in range(rows)
        for x in range(columns)
    ]
    faces = []
    for y in range(rows - 1):
        for x in range(columns - 1):
            a = y * columns + x
            faces.extend(((a, a + 1, a + columns + 1), (a, a + columns + 1, a + columns)))

    # This vertex has no groups and must stay at rest under both paths.
    unweighted_index = len(vertices)
    vertices.append((1.25, -0.8, 0.0))
    faces.extend(((rows * columns - 1, unweighted_index, rows * columns - columns),))

    mesh = bpy.data.meshes.new("GPU Skinning Mesh")
    mesh.from_pydata(vertices, [], faces)
    # Active UV has a `pos` alias for the UV editor. Skinning must leave its float2 data alone.
    uv = mesh.uv_layers.new(name="UVMap")
    for loop in mesh.loops:
        x, y, _ = vertices[loop.vertex_index]
        uv.uv[loop.index].vector = (0.5 + 0.32 * x, 0.5 + 0.32 * y)
    mesh.materials.append(make_material())

    bone_names = [f"Skin.{i}" for i in range(5)]
    return mesh, bone_names, unweighted_index


def make_rig():
    bpy.ops.object.armature_add(location=(0.18, -0.12, 0.0))
    rig = bpy.context.object
    rig.name = "GPU Skinning Rig"
    rig.rotation_euler.z = 0.17
    rig.scale = (1.08, 0.92, 1.0)

    bpy.ops.object.mode_set(mode="EDIT")
    edit_bones = rig.data.edit_bones
    first = edit_bones[0]
    first.name = "Skin.0"
    first.head = (0.0, -1.05, 0.0)
    first.tail = (0.0, -0.63, 0.0)
    bones = [first]
    for index in range(1, 5):
        bone = edit_bones.new(f"Skin.{index}")
        bone.head = (0.0, -1.05 + index * 0.42, 0.0)
        bone.tail = (0.0, -1.05 + (index + 1) * 0.42, 0.0)
        bone.parent = bones[-1]
        bone.use_connect = True
        bones.append(bone)
    bpy.ops.object.mode_set(mode="OBJECT")
    for index, bone in enumerate(rig.pose.bones):
        bone.rotation_mode = "XYZ"
        bone.rotation_euler = (0.0, 0.0, 0.0)
    return rig


def make_skinned_object(name, mesh, rig, bone_names, use_gpu):
    obj = bpy.data.objects.new(name, mesh.copy())
    bpy.context.scene.collection.objects.link(obj)
    obj.location = (-0.11, 0.08, 0.0)
    obj.rotation_euler.z = -0.21
    obj.scale = (1.03, 0.97, 1.0)
    weights = (0.10, 0.20, 0.30, 0.40, 0.50)
    groups = [obj.vertex_groups.new(name=name) for name in bone_names]
    for vertex in obj.data.vertices:
        if vertex.index == len(obj.data.vertices) - 1:
            continue
        for group, weight in zip(groups, weights):
            group.add((vertex.index,), weight, "REPLACE")
    armature = obj.modifiers.new("Armature", "ARMATURE")
    armature.object = rig
    assert armature.use_gpu_skinning is False
    armature.use_gpu_skinning = use_gpu
    return obj, armature


def pose_rig(rig, phase):
    angles = (0.10, -0.18, 0.28, -0.38, 0.52)
    for bone, angle in zip(rig.pose.bones, angles):
        bone.rotation_euler = (0.0, 0.0, angle * phase)
    rig.update_tag(refresh={"DATA"})
    bpy.context.view_layer.update()


def local_positions(obj):
    evaluated = obj.evaluated_get(bpy.context.evaluated_depsgraph_get())
    return np.asarray([vertex.co[:] for vertex in evaluated.data.vertices], dtype=np.float32)


def make_scene():
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.render.resolution_x = SIZE
    scene.render.resolution_y = SIZE
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.world = bpy.data.worlds.new("GPU Skinning World")
    scene.world.color = (0.0, 0.0, 0.0)
    scene.eevee.taa_render_samples = 1

    bpy.ops.object.camera_add(location=(0.0, 0.0, 8.0))
    camera = bpy.context.object
    camera.data.type = "ORTHO"
    camera.data.ortho_scale = 3.05
    camera.rotation_euler = (0.0, 0.0, 0.0)
    scene.camera = camera

    mesh, bone_names, unweighted_index = make_mesh()
    rig = make_rig()
    cpu, cpu_armature = make_skinned_object("CPU Reference", mesh, rig, bone_names, False)
    gpu_obj, gpu_armature = make_skinned_object("GPU Skinning", mesh, rig, bone_names, True)
    for obj in (cpu, gpu_obj):
        obj.data.materials.clear()
        obj.data.materials.append(mesh.materials[0])
    return scene, camera, rig, cpu, gpu_obj, cpu_armature, gpu_armature, unweighted_index


def framebuffer_image(offscreen, scene, view_layer, space, region, view, projection):
    offscreen.draw_view3d(scene, view_layer, space, region, view, projection)
    with offscreen.bind():
        pixels = gpu.state.active_framebuffer_get().read_color(0, 0, SIZE, SIZE, 4, 0, "UBYTE")
    return np.asarray(pixels, dtype=np.float32).reshape(SIZE, SIZE, 4)[:, :, :3]


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    gpu.init()
    scene, camera, rig, cpu, gpu_obj, cpu_armature, gpu_armature, unweighted = make_scene()
    assert cpu.type == gpu_obj.type == "MESH"
    assert cpu.mode == gpu_obj.mode == "OBJECT"
    assert gpu_armature.use_gpu_skinning
    assert not cpu_armature.use_gpu_skinning

    # Preserve-volume is explicitly ineligible and must fall back to CPU evaluation.
    preserve = gpu_obj.copy()
    preserve.data = gpu_obj.data.copy()
    scene.collection.objects.link(preserve)
    preserve.name = "GPU Skinning Preserve Volume Fallback"
    preserve_armature = preserve.modifiers["Armature"]
    preserve_armature.use_deform_preserve_volume = True

    # A downstream modifier must prevent GPU skinning rather than being skipped.
    downstream = gpu_obj.copy()
    downstream.data = gpu_obj.data.copy()
    scene.collection.objects.link(downstream)
    downstream.name = "GPU Skinning Downstream Fallback"
    solidify = downstream.modifiers.new("Downstream Solidify", "SOLIDIFY")
    solidify.thickness = 0.08

    dg = bpy.context.evaluated_depsgraph_get()
    rest = np.asarray([vertex.co[:] for vertex in gpu_obj.data.vertices], dtype=np.float32)
    pose_rig(rig, 1.0)
    cpu_positions = local_positions(cpu)
    gpu_positions = local_positions(gpu_obj)
    preserve_positions = local_positions(preserve)
    downstream_eval = downstream.evaluated_get(dg)
    assert np.max(np.abs(cpu_positions - rest)) > 0.05, "CPU reference did not deform"
    assert np.max(np.abs(gpu_positions - rest)) < EPSILON, "GPU object was deformed on CPU"
    assert np.max(np.abs(preserve_positions - rest)) > 0.05, "preserve-volume fallback was skipped"
    assert len(downstream_eval.data.vertices) > len(rest), "downstream modifier was skipped"
    assert np.max(np.abs(gpu_positions[unweighted] - rest[unweighted])) < EPSILON, "unweighted vertex moved"

    if bpy.app.build_options.cycles:
        # Switch without changing the frame or pose. Do not lose the saved EEVEE setting.
        for engine, expected in (("CYCLES", cpu_positions), ("BLENDER_EEVEE", rest)):
            scene.render.engine = engine
            bpy.context.view_layer.update()
            assert gpu_armature.use_gpu_skinning
            np.testing.assert_allclose(local_positions(gpu_obj), expected, rtol=0, atol=EPSILON, err_msg=engine)
        dg = bpy.context.evaluated_depsgraph_get()

    area = next(area for area in bpy.context.screen.areas if area.type == "VIEW_3D")
    region = next(region for region in area.regions if region.type == "WINDOW")
    space = area.spaces.active
    space.overlay.show_overlays = False
    space.shading.type = "RENDERED"
    view = camera.matrix_world.inverted()
    projection = camera.calc_matrix_camera(dg, x=SIZE, y=SIZE)
    offscreen = gpu.types.GPUOffScreen(SIZE, SIZE)
    rig.hide_set(True)
    preserve.hide_set(True)
    downstream.hide_set(True)
    previous = None
    try:
        for phase in (0.0, 0.7, -0.8, 1.0):
            pose_rig(rig, phase)
            cpu.hide_set(False)
            gpu_obj.hide_set(True)
            bpy.context.view_layer.update()
            for _ in range(3):
                framebuffer_image(offscreen, scene, bpy.context.view_layer, space, region, view, projection)
            cpu_image = framebuffer_image(
                offscreen, scene, bpy.context.view_layer, space, region, view, projection
            )
            cpu.hide_set(True)
            gpu_obj.hide_set(False)
            bpy.context.view_layer.update()
            for _ in range(3):
                framebuffer_image(offscreen, scene, bpy.context.view_layer, space, region, view, projection)
            gpu_image = framebuffer_image(
                offscreen, scene, bpy.context.view_layer, space, region, view, projection
            )
            cpu_mask = np.max(cpu_image, axis=2) > 32.0
            gpu_mask = np.max(gpu_image, axis=2) > 32.0
            union = np.logical_or(cpu_mask, gpu_mask).sum()
            overlap = np.logical_and(cpu_mask, gpu_mask).sum() / max(union, 1)
            error = np.abs(cpu_image - gpu_image).mean() / 255.0
            movement = 0.0 if previous is None else np.abs(gpu_image - previous).mean() / 255.0
            print(
                "phase",
                phase,
                "silhouette_iou",
                overlap,
                "image_error",
                error,
                "movement",
                movement,
                flush=True,
            )
            assert overlap > 0.98, (phase, "GPU silhouette diverged from CPU")
            assert error < 0.001, (phase, "GPU UV gradient diverged from CPU")
            if previous is not None:
                assert movement > 0.005, (phase, "pose did not move the rendered mesh")
            previous = gpu_image

        # Keep the GPU object visible across edits. Hiding it between draws drops its cache.
        def capture():
            bpy.context.view_layer.update()
            for _ in range(3):
                framebuffer_image(offscreen, scene, bpy.context.view_layer, space, region, view, projection)
            return framebuffer_image(offscreen, scene, bpy.context.view_layer, space, region, view, projection)

        def check_edit(label, edit, restore):
            edit()
            edited = capture()
            assert np.abs(edited - previous).mean() / 255.0 > 0.001, (label, "stale deformation")
            restore()
            assert np.abs(capture() - previous).mean() / 255.0 < 0.001, (label, "restore failed")

        check_edit("pose", lambda: pose_rig(rig, -0.5), lambda: pose_rig(rig, 1.0))
        weights = [v.groups[4] for v in gpu_obj.data.vertices if v.index != unweighted]

        def set_weights(value):
            for weight in weights:
                weight.weight = value

        # Reuse RNA elements obtained before the draw, not just freshly acquired write handles.
        capture()
        check_edit("weights", lambda: set_weights(0.0), lambda: set_weights(0.5))
        bone = rig.data.bones["Skin.4"]
        check_edit("deform group", lambda: setattr(bone, "use_deform", False),
                   lambda: setattr(bone, "use_deform", True))

        def translate_base(offset):
            for vertex in gpu_obj.data.vertices:
                vertex.co.x += offset
            gpu_obj.data.update()

        check_edit("positions", lambda: translate_base(0.2), lambda: translate_base(-0.2))

        # Reversing the winding permutes the corner-to-vertex map without resizing it.
        # A two-sided emission material must still show the same non-uniform deformation.
        gpu_obj.vertex_groups[4].remove(list(range(0, unweighted, 2)))
        before_flip = capture()
        assert np.abs(before_flip - previous).mean() / 255.0 > 0.001
        gpu_obj.data.flip_normals()
        gpu_obj.data.update()
        assert np.abs(capture() - before_flip).mean() / 255.0 < 0.001, "stale corner mapping"

        # Force position, normal and tangent VBOs to be requested together.
        tree = gpu_obj.data.materials[0].node_tree
        tangent = tree.nodes.new("ShaderNodeTangent")
        tangent.direction_type = "UV_MAP"
        tangent.uv_map = "UVMap"
        geometry = tree.nodes.new("ShaderNodeNewGeometry")
        add = tree.nodes.new("ShaderNodeVectorMath")
        add.operation = "ADD"
        tree.links.new(geometry.outputs["Normal"], add.inputs[0])
        tree.links.new(tangent.outputs[0], add.inputs[1])
        emission = next(node for node in tree.nodes if node.type == "EMISSION")
        tree.links.new(add.outputs[0], emission.inputs["Color"])
        for high_quality in (False, True):
            scene.render.use_high_quality_normals = high_quality
            previous = capture()
            assert previous.max() > 32.0
            check_edit("tangent space", lambda: pose_rig(rig, -0.5), lambda: pose_rig(rig, 1.0))

        # Follow a translated root so the posed surface is visible but its rest bounds are not.
        rig.pose.bones[0].location.x = 6.0
        pose_rig(rig, 0.0)
        view.translation -= rig.matrix_world.to_3x3() @ rig.pose.bones[0].location
        gpu_near = capture()
        gpu_obj.hide_set(True)
        cpu.hide_set(False)
        cpu_near = capture()
        cpu_mask = cpu_near.max(axis=2) > 32
        gpu_mask = gpu_near.max(axis=2) > 32
        assert cpu_mask.sum() > 100
        assert (cpu_mask & gpu_mask).sum() / (cpu_mask | gpu_mask).sum() > 0.98, "rest bounds culled pose"
    finally:
        offscreen.free()

    print("EEVEE GPU armature skinning: PASS", flush=True)


if __name__ == "__main__":
    main()
