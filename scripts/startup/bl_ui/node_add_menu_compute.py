# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

from bl_ui import node_add_menu


class NODE_MT_compute_node_input_base(node_add_menu.NodeMenu):
    bl_label = "Input"

    def draw(self, _context):
        for node_type in (
            "ComputeNodeCurrentInstance", "ComputeNodeIndex", "ComputeNodeLODSource",
            "ComputeNodeStreamInfo", "ComputeNodeBufferInfo", "ComputeNodeNamedAttribute",
            "ComputeNodeTime", "ComputeNodeCamera", "ComputeNodeRandom",
            "ShaderNodeValue", "ShaderNodeRGB", "FunctionNodeInputVector",
        ):
            self.node_operator(self.layout, node_type)


class NODE_MT_compute_node_instances_base(node_add_menu.NodeMenu):
    bl_label = "Instances"

    def draw(self, _context):
        for node_type in (
            "ComputeNodeDuplicateInstances", "ComputeNodeTransformInstances",
            "ComputeNodeTransformInstancesMatrix",
            "ComputeNodeJoinInstances", "ComputeNodeDeleteInstances",
            "ComputeNodeSelectLOD", "ComputeNodeSetAttribute",
        ):
            self.node_operator(self.layout, node_type)


class NODE_MT_compute_node_buffer_base(node_add_menu.NodeMenu):
    bl_label = "Buffer"

    def draw(self, _context):
        for node_type in (
            "ComputeNodeBufferAllocate", "ComputeNodeBufferFill",
            "ComputeNodeBufferRead", "ComputeNodeBufferWrite",
            "ComputeNodeBufferAtomicAdd", "ComputeNodeBufferAtomicMin",
            "ComputeNodeBufferAtomicMax", "ComputeNodeBufferCompact",
            "ComputeNodeBufferPrefixSum", "ComputeNodeBufferReduce",
        ):
            self.node_operator(self.layout, node_type)


class NODE_MT_compute_node_output_base(node_add_menu.NodeMenu):
    bl_label = "Output"

    def draw(self, _context):
        self.node_operator(self.layout, "ComputeNodeOutput")


class NODE_MT_compute_node_utilities_base(node_add_menu.NodeMenu):
    bl_label = "Utilities"

    def draw(self, context):
        self.node_operator_with_searchable_enum(
            context, self.layout, "ShaderNodeMath", "operation",
            defaults_callback=node_add_menu.set_math_node_default_props,
        )
        self.node_operator_with_searchable_enum(
            context, self.layout, "ShaderNodeVectorMath", "operation",
            defaults_callback=node_add_menu.set_vector_math_node_defaults,
        )
        self.node_operator(self.layout, "ComputeNodeComposeMatrix")
        self.node_operator(self.layout, "ComputeNodeCompare")
        self.node_operator(self.layout, "ComputeNodeSwitch")
        self.node_operator(self.layout, "ShaderNodeClamp")
        self.node_operator(self.layout, "ShaderNodeMapRange")
        self.node_operator(self.layout, "ShaderNodeMix")
        self.node_operator(self.layout, "ShaderNodeCombineXYZ")
        self.node_operator(self.layout, "ShaderNodeSeparateXYZ")


class NODE_MT_compute_node_layout_base(node_add_menu.NodeMenu):
    bl_label = "Layout"

    def draw(self, _context):
        self.node_operator(self.layout, "NodeFrame", search_weight=-1)
        self.node_operator(self.layout, "NodeReroute")


class NODE_MT_compute_node_all_base(node_add_menu.NodeMenu):
    bl_label = ""
    menu_path = "Root"

    def draw(self, _context):
        for category in ("Input", "Instances", "Buffer", "Output", "Utilities"):
            self.draw_menu(self.layout, category)
        self.layout.separator()
        self.draw_menu(self.layout, "Group")
        self.draw_menu(self.layout, "Layout")


_base_menus = {
    "input": NODE_MT_compute_node_input_base,
    "instances": NODE_MT_compute_node_instances_base,
    "buffer": NODE_MT_compute_node_buffer_base,
    "output": NODE_MT_compute_node_output_base,
    "utilities": NODE_MT_compute_node_utilities_base,
    "layout": NODE_MT_compute_node_layout_base,
}

add_menus = node_add_menu.generate_menus(
    {**{f"NODE_MT_compute_node_{name}_add": menu for name, menu in _base_menus.items()},
     "NODE_MT_compute_node_add_all": NODE_MT_compute_node_all_base},
    template=node_add_menu.AddNodeMenu,
    base_dict=node_add_menu.add_base_pathing_dict,
)

swap_menus = node_add_menu.generate_menus(
    {**{f"NODE_MT_compute_node_{name}_swap": menu for name, menu in _base_menus.items()},
     "NODE_MT_compute_node_swap_all": NODE_MT_compute_node_all_base},
    template=node_add_menu.SwapNodeMenu,
    base_dict=node_add_menu.swap_base_pathing_dict,
)

classes = (*add_menus, *swap_menus)
