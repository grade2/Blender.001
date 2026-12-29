# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Compare animated attribute-only redraws with cold EEVEE extraction in background Blender."""

import bpy
import gpu
import numpy as np


def make_object():
    n = 80
    verts = [(x / n - 0.5, y / n - 0.5, 0.0) for y in range(n + 1) for x in range(n + 1)]
    faces = []
    for y in range(n):
        for x in range(n):
            a = y * (n + 1) + x
            faces.extend([(a, a + 1, a + n + 2), (a, a + n + 2, a + n + 1)])
    mesh = bpy.data.meshes.new("Grid")
    mesh.from_pydata(verts, [], faces)
    mesh.uv_layers.new(name="UV")
    obj = bpy.data.objects.new("Animated grid", mesh)
    bpy.context.scene.collection.objects.link(obj)
    for index in range(2):
        mat = bpy.data.materials.new(f"Display {index}")
        mesh.materials.append(mat)
        tree = mat.node_tree
        tree.nodes.clear()
        emit = tree.nodes.new("ShaderNodeEmission")
        output = tree.nodes.new("ShaderNodeOutputMaterial")
        tree.links.new(emit.outputs[0], output.inputs["Surface"])
        if index == 1:
            emit.inputs["Color"].default_value = (0.0, 0.0, 0.0, 1.0)
            continue
        attr = tree.nodes.new("ShaderNodeAttribute")
        attr.attribute_name = "test_factor"
        uv = tree.nodes.new("ShaderNodeUVMap")
        uv.uv_map = "UV"
        normal = tree.nodes.new("ShaderNodeNewGeometry")
        tangent = tree.nodes.new("ShaderNodeTangent")
        tangent.direction_type = "UV_MAP"
        tangent.uv_map = "UV"
        combine = tree.nodes.new("ShaderNodeCombineXYZ")
        tree.links.new(attr.outputs["Fac"], combine.inputs[0])
        tree.links.new(uv.outputs[0], combine.inputs[1])
        mix = tree.nodes.new("ShaderNodeVectorMath")
        mix.operation = "ADD"
        tree.links.new(normal.outputs["Normal"], mix.inputs[0])
        tree.links.new(tangent.outputs[0], mix.inputs[1])
        tree.links.new(mix.outputs[0], combine.inputs[2])
        tree.links.new(combine.outputs[0], emit.inputs["Color"])

    group = bpy.data.node_groups.new("Store", "GeometryNodeTree")
    for direction in ("INPUT", "OUTPUT"):
        group.interface.new_socket(name="Geometry", in_out=direction, socket_type="NodeSocketGeometry")
    store = group.nodes.new("GeometryNodeStoreNamedAttribute")
    store.data_type = "FLOAT"
    store.domain = "POINT"
    store.inputs["Name"].default_value = "test_factor"
    group.links.new(group.nodes.new("NodeGroupInput").outputs[0], store.inputs["Geometry"])
    group.links.new(store.outputs[0], group.nodes.new("NodeGroupOutput").inputs[0])
    obj.modifiers.new("Store", "NODES").node_group = group
    return obj, store.inputs["Value"]


def main():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    gpu.init()
    scene = bpy.context.scene
    scene.render.engine = "BLENDER_EEVEE"
    scene.eevee.taa_samples = 1
    scene.render.film_transparent = True
    bpy.ops.object.camera_add(location=(0, 0, 2))
    camera = bpy.context.object
    camera.data.type = "ORTHO"
    camera.data.ortho_scale = 1.4
    scene.camera = camera
    obj, value = make_object()
    mesh = obj.data
    pos = np.array([v.co[:] for v in mesh.vertices], dtype=np.float32)
    uv = pos[[loop.vertex_index for loop in mesh.loops], :2] + 0.5
    mesh.uv_layers[0].data.foreach_set("uv", uv.ravel())
    mesh.update()
    layer = bpy.context.view_layer
    area = next(a for a in bpy.context.screen.areas if a.type == "VIEW_3D")
    region = next(r for r in area.regions if r.type == "WINDOW")
    space = area.spaces.active
    space.overlay.show_overlays = False
    space.shading.type = "RENDERED"
    size = 192
    dg = bpy.context.evaluated_depsgraph_get()
    view = camera.matrix_world.inverted()
    projection = camera.calc_matrix_camera(dg, x=size, y=size)
    off = gpu.types.GPUOffScreen(size, size)

    def draw():
        off.draw_view3d(scene, layer, space, region, view, projection)
        with off.bind():
            pixels = gpu.state.active_framebuffer_get().read_color(0, 0, size, size, 4, 0, "UBYTE")
            return np.array(pixels, dtype=np.float32)

    def update():
        obj.update_tag(refresh={"DATA"})
        layer.update()

    value.default_value = 0.1
    update()
    for _ in range(4):
        previous = draw()
    for case in ("factor", "uv", "normal", "position", "material", "restore"):
        if case == "factor":
            value.default_value = 0.8
        elif case == "uv":
            mesh.uv_layers[0].data.foreach_set("uv", (1.0 - uv).ravel())
        elif case == "normal":
            mesh.normals_split_custom_set([(0.6, 0.0, 0.8)] * len(mesh.loops))
        elif case == "position":
            pos[:, 0] += 0.12
            mesh.vertices.foreach_set("co", pos.ravel())
        else:
            ids = np.zeros(len(mesh.polygons), dtype=np.int32)
            if case == "material":
                ids[:len(ids) // 2] = 1
            mesh.polygons.foreach_set("material_index", ids)
        mesh.update()
        update()
        warm = draw()
        # Discard batches on the *same* evaluated mesh for the independent reference.
        obj.evaluated_get(dg).data.update_gpu_tag()
        cold = draw()
        delta = np.abs(warm - previous).mean()
        error = np.abs(warm - cold).mean()
        print(case, "change", delta, "error", error, flush=True)
        assert delta > 0.2, (case, "expected a visible change")
        assert error < 0.1, (case, "stale buffer")
        previous = cold

    # A tangent request also forces full corner normals when simplification is enabled.
    scene.render.use_simplify = True
    scene.render.use_simplify_normals = True
    tree = mesh.materials[0].node_tree
    tangent = next(n for n in tree.nodes if n.type == "TANGENT")
    mix = next(n for n in tree.nodes if n.type == "VECT_MATH")
    for enabled in (True, False, True):
        if not enabled:
            tree.links.remove(mix.inputs[1].links[0])
        elif not mix.inputs[1].is_linked:
            tree.links.new(tangent.outputs[0], mix.inputs[1])
        update()
        warm = draw()
        obj.evaluated_get(dg).data.update_gpu_tag()
        cold = draw()
        error = np.abs(warm - cold).mean()
        print("simplified normals, tangent", enabled, "error", error, flush=True)
        assert error < 0.1, (enabled, "wrong normal mode")
    off.free()


if __name__ == "__main__":
    main()
