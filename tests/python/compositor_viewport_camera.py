# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Run with a graphics session: blender --factory-startup --python-exit-code 1 --python <this file>."""

import os
from pathlib import Path
import sys
import tempfile
import traceback

import bpy
from mathutils import Euler


def new_camera(scene, name, lens, location):
    data = bpy.data.cameras.new(name)
    data.lens = lens
    data.clip_start = lens / 100
    data.clip_end = lens * 3
    data.shift_x, data.shift_y = (0.11, -0.08)
    camera = bpy.data.objects.new(name, data)
    scene.collection.objects.link(camera)
    camera.location = location
    camera.rotation_euler = (0.3, -0.2, 0.9)
    return camera


class Probe:
    """Report projection, camera settings, and world transform in RGB, respectively."""

    def __init__(self, scene):
        self.tree = tree = bpy.data.node_groups.new('Viewport Camera Test', 'CompositorNodeTree')
        scene.compositor_effects.clear()
        effect = scene.compositor_effects.new('Camera Probe')
        effect.node_group = tree
        effect.enable_for_preview = effect.enable_for_render = True
        tree.interface.new_socket(name='Image', in_out='OUTPUT', socket_type='NodeSocketColor')
        output = tree.nodes.new('NodeGroupOutput')
        color = tree.nodes.new('CompositorNodeCombineColor')
        tree.links.new(color.outputs[0], output.inputs['Image'])
        self.active = tree.nodes.new('GeometryNodeInputActiveCamera').outputs['Active Camera']
        camera_info = tree.nodes.new('GeometryNodeCameraInfo')
        object_info = tree.nodes.new('GeometryNodeObjectInfo')
        self.camera_input = camera_info.inputs['Camera']
        self.object_input = object_info.inputs['Object']
        self.inputs = (
            self.connect_checks(color.inputs[0], self.matrix_elements(camera_info.outputs['Projection Matrix'])),
            self.connect_checks(color.inputs[1], [camera_info.outputs[name] for name in (
                'Focal Length', 'Clip Start', 'Clip End', 'Is Orthographic', 'Orthographic Scale',
            )]),
            self.connect_checks(color.inputs[2], self.matrix_elements(object_info.outputs['Transform'])),
        )
        color.inputs[3].default_value = 1.0

    def matrix_elements(self, source):
        separate = self.tree.nodes.new('FunctionNodeSeparateMatrix')
        self.tree.links.new(source, separate.inputs['Matrix'])
        return [separate.outputs[f'Column {col} Row {row}'] for col in range(1, 5) for row in range(1, 5)]

    def connect_checks(self, target, sources):
        # A channel is white only when every value in that group matches.
        checks = []
        for source in sources:
            compare = self.tree.nodes.new('ShaderNodeMath')
            compare.operation = 'COMPARE'
            compare.inputs[2].default_value = 0.0001
            self.tree.links.new(source, compare.inputs[0])
            checks.append(compare)
        result = checks[0].outputs[0]
        for compare in checks[1:]:
            both = self.tree.nodes.new('ShaderNodeMath')
            both.operation = 'MULTIPLY'
            self.tree.links.new(result, both.inputs[0])
            self.tree.links.new(compare.outputs[0], both.inputs[1])
            result = both.outputs[0]
        self.tree.links.new(result, target)
        return [compare.inputs[1] for compare in checks]

    def configure(self, projection, settings, transform, explicit=None):
        for socket in (self.camera_input, self.object_input):
            for link in list(socket.links):
                self.tree.links.remove(link)
            socket.default_value = explicit
            if explicit is None:
                self.tree.links.new(self.active, socket)
        for sockets, values in zip(self.inputs, (self.flatten(projection), settings, self.flatten(transform)),
                                   strict=True):
            for socket, value in zip(sockets, values, strict=True):
                socket.default_value = value

    @staticmethod
    def flatten(matrix):
        return [matrix[row][col] for col in range(4) for row in range(4)]


def camera_reference(scene, camera):
    depsgraph = bpy.context.evaluated_depsgraph_get()
    evaluated = camera.evaluated_get(depsgraph)
    render = scene.render
    projection = evaluated.calc_matrix_camera(
        depsgraph, x=render.resolution_x, y=render.resolution_y,
        scale_x=render.pixel_aspect_x, scale_y=render.pixel_aspect_y,
    )
    data = evaluated.data
    settings = (data.lens, data.clip_start, data.clip_end, data.type == 'ORTHO', data.ortho_scale)
    return projection, settings, evaluated.matrix_world


class ViewportCameraTest:
    def __init__(self):
        if bpy.app.background:
            raise RuntimeError('The viewport camera test requires a Blender window; omit --background')
        self.window = bpy.context.window_manager.windows[0]
        self.area = next(area for area in self.window.screen.areas if area.type == 'VIEW_3D')
        self.region = next(region for region in self.area.regions if region.type == 'WINDOW')
        self.space = space = self.area.spaces.active
        self.view = space.region_3d
        self.scene = scene = self.window.scene
        self.failures = []
        self.pending = None

        for obj in list(scene.objects):
            bpy.data.objects.remove(obj, do_unlink=True)
        self.scene_camera = new_camera(scene, 'Scene Camera', 29, (4, 5, 8))
        self.local_camera = new_camera(scene, 'Local Camera', 80, (-8, 6, 4))
        # The local camera must be read from the depsgraph, not from its original datablock.
        self.local_camera.driver_add('location', 0).driver.expression = '3 + frame / 4'
        self.local_camera.data.driver_add('lens').driver.expression = '70 + frame / 2'
        scene.camera = self.scene_camera
        scene.render.engine = 'BLENDER_EEVEE'
        scene.render.resolution_x, scene.render.resolution_y = (48, 28)
        scene.render.resolution_percentage = 100
        scene.render.pixel_aspect_x, scene.render.pixel_aspect_y = (1.0, 1.4)
        scene.render.image_settings.file_format = 'OPEN_EXR'
        scene.render.compositor_device = 'CPU'
        scene.view_settings.view_transform = 'Standard'
        space.use_local_camera = True
        space.camera = self.local_camera
        space.overlay.show_overlays = False
        space.show_gizmo = False
        space.shading.type = 'RENDERED'
        space.shading.use_compositor = 'ALWAYS'

        self.probe = Probe(scene)
        # Each case specifies the projection mode and any object used as the Camera Info reference.
        self.cases = iter([
            ('explicit camera in free view', 'PERSP', self.scene_camera, self.scene_camera, False),
            ('free perspective', 'PERSP', None, None, False),
            ('free orthographic', 'ORTHO', None, None, False),
            ('local camera view', 'CAMERA', self.local_camera, None, False),
            ('back to free perspective', 'PERSP', None, None, False),
            ('free perspective without a scene camera', 'PERSP', None, None, True),
        ])

    def prepare_case(self, mode, reference, explicit, *, without_scene_camera):
        view, space = self.view, self.space
        if without_scene_camera:
            self.scene.camera = None
        view.view_perspective = mode
        if mode != 'CAMERA':
            # Change both the world-space pose and projection between draws.
            view.view_location = (1.5, -2.25, 0.75) if mode == 'ORTHO' else (-1.25, 2.5, 3.75)
            view.view_rotation = Euler((0.42, -0.6, 1.0 if mode == 'ORTHO' else 0.8)).to_quaternion()
            view.view_distance = 11.0 if mode == 'ORTHO' else 6.5
            if without_scene_camera:
                view.view_distance = 8.0
            space.lens = 44.0 if mode == 'ORTHO' else 61.0
            space.clip_start, space.clip_end = (0.4, 154.0)
        bpy.context.view_layer.update()
        view.update()
        if reference is not None:
            expected = camera_reference(self.scene, reference)
        else:
            is_ortho = mode == 'ORTHO'
            near, far = (-space.clip_end / 2, space.clip_end / 2) if is_ortho else (space.clip_start, space.clip_end)
            # Free views use Blender's default 36 mm sensor width.
            scale = view.view_distance * 36.0 / space.lens if is_ortho else 1.0
            settings = (space.lens, near, far, is_ortho, scale)
            expected = view.window_matrix, settings, view.view_matrix.inverted()
        self.probe.configure(*expected, explicit=explicit)
        self.area.tag_redraw()

    def read_viewport(self):
        # Read the presented viewport. A POST_PIXEL draw handler sees only the overlay buffer.
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'viewport.png'
            result = bpy.ops.screen.screenshot_area(filepath=str(path))
            if result != {'FINISHED'}:
                raise RuntimeError(f'Viewport screenshot did not finish: {result}')
            image = bpy.data.images.load(str(path))
            try:
                x = self.region.x - self.area.x + self.region.width // 2
                y = self.region.y - self.area.y + self.region.height // 2
                offset = 4 * (y * image.size[0] + x)
                return tuple(image.pixels[offset:offset + 3])
            finally:
                bpy.data.images.remove(image)

    def check(self, label, pixel):
        groups = ('Projection Matrix', 'Camera Info settings', 'Object Info Transform')
        failed = [group for group, value in zip(groups, pixel, strict=True) if not 0.9 <= value <= 1.1]
        print(f'{label}: {pixel}' + (f' FAILED ({", ".join(failed)})' if failed else ' PASS'), flush=True)
        if failed:
            self.failures.append(label)

    def check_final_render(self):
        self.scene.camera = self.scene_camera
        bpy.context.view_layer.update()
        self.probe.configure(*camera_reference(self.scene, self.scene_camera))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'camera_probe.exr'
            self.scene.render.filepath = str(path)
            result = bpy.ops.render.render(write_still=True)
            if result != {'FINISHED'}:
                raise RuntimeError(f'Final render did not finish: {result}')
            image = bpy.data.images.load(str(path))
            try:
                self.check('final render uses scene camera', tuple(image.pixels[:3]))
            finally:
                bpy.data.images.remove(image)

    def tick(self):
        with bpy.context.temp_override(window=self.window, area=self.area, region=self.region):
            if self.pending is not None:
                self.check(self.pending, self.read_viewport())
                self.pending = None
            case = next(self.cases, None)
            if case is not None:
                self.pending, mode, reference, explicit, without_scene_camera = case
                self.prepare_case(mode, reference, explicit, without_scene_camera=without_scene_camera)
                return 0.1
            self.check_final_render()
            if self.failures:
                raise AssertionError('Failed camera cases: ' + ', '.join(self.failures))
            print('Viewport camera regression passed', flush=True)
            bpy.ops.wm.quit_blender()
            return None


def main():
    bpy.context.preferences.view.show_splash = False
    test = ViewportCameraTest()

    def tick():
        try:
            return test.tick()
        except Exception:
            traceback.print_exc()
            # Timer exceptions do not propagate to Blender's --python-exit-code handler.
            sys.stderr.flush()
            sys.stdout.flush()
            os._exit(1)

    bpy.app.timers.register(tick, first_interval=0.1)


if __name__ == '__main__':
    main()
