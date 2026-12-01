# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

from bl_ui import node_add_menu


class NODE_MT_vertex_node_input_base(node_add_menu.NodeMenu):
    bl_label = "Input"

    def draw(self, _context):
        layout = self.layout
        self.node_operator(layout, "VertexNodeInput")
        self.node_operator(layout, "VertexNodeAttribute")
        self.node_operator(layout, "VertexNodeUVMap")
        self.node_operator(layout, "VertexNodeGridSample")
        self.node_operator(layout, "ShaderNodeValue")


class NODE_MT_vertex_node_output_base(node_add_menu.NodeMenu):
    bl_label = "Output"

    def draw(self, _context):
        self.node_operator(self.layout, "VertexNodeOutput")


class NODE_MT_vertex_node_texture_base(node_add_menu.NodeMenu):
    bl_label = "Texture"

    def draw(self, _context):
        self.node_operator(self.layout, "VertexNodeTextureSampleLOD")


class NODE_MT_vertex_node_utilities_base(node_add_menu.NodeMenu):
    bl_label = "Utilities"

    def draw(self, context):
        layout = self.layout
        self.node_operator_with_searchable_enum(
            context, layout, "ShaderNodeMath", "operation",
            defaults_callback=node_add_menu.set_math_node_default_props,
        )
        self.node_operator_with_searchable_enum(
            context, layout, "ShaderNodeVectorMath", "operation",
            defaults_callback=node_add_menu.set_vector_math_node_defaults,
        )
        self.node_operator(layout, "ShaderNodeCombineXYZ")
        self.node_operator(layout, "ShaderNodeSeparateXYZ")
        self.node_operator(layout, "ShaderNodeVectorTransform")


class NODE_MT_vertex_node_layout_base(node_add_menu.NodeMenu):
    bl_label = "Layout"

    def draw(self, _context):
        self.node_operator(self.layout, "NodeFrame", search_weight=-1)
        self.node_operator(self.layout, "NodeReroute")


class NODE_MT_vertex_node_all_base(node_add_menu.NodeMenu):
    bl_label = ""
    menu_path = "Root"

    def draw(self, _context):
        layout = self.layout
        self.draw_menu(layout, "Input")
        self.draw_menu(layout, "Output")
        self.draw_menu(layout, "Texture")
        self.draw_menu(layout, "Utilities")
        layout.separator()
        self.draw_menu(layout, "Group")
        self.draw_menu(layout, "Layout")


add_menus = node_add_menu.generate_menus(
    {
        "NODE_MT_vertex_node_input_add": NODE_MT_vertex_node_input_base,
        "NODE_MT_vertex_node_output_add": NODE_MT_vertex_node_output_base,
        "NODE_MT_vertex_node_texture_add": NODE_MT_vertex_node_texture_base,
        "NODE_MT_vertex_node_utilities_add": NODE_MT_vertex_node_utilities_base,
        "NODE_MT_vertex_node_layout_add": NODE_MT_vertex_node_layout_base,
        "NODE_MT_vertex_node_add_all": NODE_MT_vertex_node_all_base,
    },
    template=node_add_menu.AddNodeMenu,
    base_dict=node_add_menu.add_base_pathing_dict,
)

swap_menus = node_add_menu.generate_menus(
    {
        "NODE_MT_vertex_node_input_swap": NODE_MT_vertex_node_input_base,
        "NODE_MT_vertex_node_output_swap": NODE_MT_vertex_node_output_base,
        "NODE_MT_vertex_node_texture_swap": NODE_MT_vertex_node_texture_base,
        "NODE_MT_vertex_node_utilities_swap": NODE_MT_vertex_node_utilities_base,
        "NODE_MT_vertex_node_layout_swap": NODE_MT_vertex_node_layout_base,
        "NODE_MT_vertex_node_swap_all": NODE_MT_vertex_node_all_base,
    },
    template=node_add_menu.SwapNodeMenu,
    base_dict=node_add_menu.swap_base_pathing_dict,
)

classes = (*add_menus, *swap_menus)
