# SPDX-License-Identifier: GPL-2.0-or-later

"""Regression: a half-transparent eye must not reveal a deeper shell or cross the eyelid."""

from pathlib import Path
import runpy
import tempfile

base = runpy.run_path(str(Path(__file__).with_name("eevee_instance_stencil.py")))
check = base["check_render"]


def main(filepath):
    scene, mask, _, eye, _ = base["make_scene"]()
    mask.stencil_mode = "WRITE"
    eye.stencil_mode = "TEST"
    eye.cull_mode = "BACK"
    eye.stencil_max_distance = 3.0
    tree = base["make_quad"](scene, "Shell", -1, 0, -5, base["EYE"])
    mix = tree.nodes.new("ShaderNodeMixShader")
    mix.inputs[0].default_value = 0.5
    tree.links.new(tree.nodes.new("ShaderNodeBsdfTransparent").outputs[0], mix.inputs[1])
    tree.links.new(base["emission"](tree, (1, 1, 1)), mix.inputs[2])
    shell, shell_count = base["make_zone"](tree, mix.outputs[0])
    shell.stencil_mode = "TEST"
    shell.cull_mode = "BACK"
    shell.stencil_queue = 10
    single = (0.5, 0, 0.5)
    check(scene, filepath, "Legacy double blend", (0.75, 0.5, 0.75))
    for node in (eye, shell):
        assert not node.use_stencil_nearest
        node.use_stencil_nearest = True
        assert node.use_smooth_normals
    check(scene, filepath, "Front layer only", single)
    eye.stencil_queue = 20
    check(scene, filepath, "Reversed queue", single)
    shell_count.default_value = 0
    tree = base["make_quad"](scene, "Lid", -1, 0, -3.5, base["BLOCKER"])
    lid, count = base["make_zone"](tree, base["emission"](tree, (1, 1, 1)))
    lid.stencil_mode = "OCCLUDE"
    check(scene, filepath, "Lid between hair and eye", base["HAIR"])
    lid.stencil_reference = 2
    check(scene, filepath, "Unrelated lid", single)
    lid.stencil_reference = 1
    scene.objects["Lid"].location.z = -1.5
    check(scene, filepath, "Lid behind eye", single)
    count.default_value = 0
    shell_count.default_value = 1
    eye.use_stencil_nearest = shell.use_stencil_nearest = False
    check(scene, filepath, "Legacy restored", (0.75, 0.25, 0.5))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        main(Path(tmp) / "eye.exr")
