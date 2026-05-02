# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

import bpy
from bpy.types import Header, Menu, Panel


class UIDESIGN_HT_header(Header):
    bl_space_type = 'UIDESIGN_EDITOR'

    def draw(self, context):
        layout = self.layout
        layout.template_header()

        UIDESIGN_MT_editor_menus.draw_collapsible(context, layout)

        space = context.space_data
        layout.separator_spacer()
        layout.prop(space, "doc_name", text="")


class UIDESIGN_MT_editor_menus(Menu):
    bl_idname = "UIDESIGN_MT_editor_menus"
    bl_label = ""

    def draw(self, _context):
        layout = self.layout
        layout.menu("UIDESIGN_MT_view")
        layout.menu("UIDESIGN_MT_select")
        layout.menu("UIDESIGN_MT_add")
        layout.menu("UIDESIGN_MT_edit")


class UIDESIGN_MT_view(Menu):
    bl_label = "View"

    def draw(self, _context):
        layout = self.layout

        layout.operator("view2d.zoom_in")
        layout.operator("view2d.zoom_out")
        layout.operator("view2d.zoom_border")

        layout.separator()

        layout.menu("INFO_MT_area")


class UIDESIGN_MT_add(Menu):
    bl_label = "Add"

    def draw(self, _context):
        layout = self.layout
        layout.operator_context = 'INVOKE_DEFAULT'
        layout.operator("uidesign.rectangle_add", text="Rectangle", icon='MESH_PLANE')
        layout.operator("uidesign.ellipse_add", text="Ellipse", icon='MESH_CIRCLE')
        layout.operator("uidesign.frame_add", text="Frame", icon='OUTLINER_OB_LATTICE')


class UIDESIGN_MT_select(Menu):
    bl_label = "Select"

    def draw(self, _context):
        layout = self.layout
        layout.operator("uidesign.select_all", text="All").action = 'SELECT'
        layout.operator("uidesign.select_all", text="None").action = 'DESELECT'
        layout.operator("uidesign.select_all", text="Invert").action = 'INVERT'
        layout.separator()
        layout.operator("uidesign.select_box", text="Box Select")


class UIDESIGN_MT_edit(Menu):
    bl_label = "Edit"

    def draw(self, _context):
        layout = self.layout
        layout.operator_context = 'INVOKE_DEFAULT'
        layout.operator("uidesign.translate", text="Move")
        layout.operator("uidesign.delete", text="Delete")


class UIDESIGN_PT_view(Panel):
    bl_space_type = 'UIDESIGN_EDITOR'
    bl_region_type = 'UI'
    bl_category = "View"
    bl_label = "View"

    def draw(self, context):
        layout = self.layout
        space = context.space_data

        col = layout.column(align=True)
        col.prop(space, "show_grid")
        col.prop(space, "show_rulers")
        col.prop(space, "snap_to_grid")

        col = layout.column(align=True)
        col.prop(space, "grid_spacing")
        col.prop(space, "grid_subdivisions")

        layout.prop(space, "background_color")


class UIDESIGN_PT_layers(Panel):
    bl_space_type = 'UIDESIGN_EDITOR'
    bl_region_type = 'UI'
    bl_category = "Layers"
    bl_label = "Layers"

    def draw(self, context):
        layout = self.layout
        space = context.space_data

        if not space.nodes:
            layout.label(text="Empty canvas", icon='INFO')
            return

        col = layout.column(align=True)
        for node in space.nodes:
            row = col.row(align=True)
            row.prop(node, "hide", text="", icon='HIDE_ON' if node.hide else 'HIDE_OFF', emboss=False)
            row.prop(node, "lock", text="", icon='LOCKED' if node.lock else 'UNLOCKED', emboss=False)
            row.prop(node, "name", text="", emboss=False)


class UIDESIGN_PT_properties(Panel):
    bl_space_type = 'UIDESIGN_EDITOR'
    bl_region_type = 'UI'
    bl_category = "Item"
    bl_label = "Item"

    def draw(self, context):
        layout = self.layout
        space = context.space_data

        # Show properties of the first selected node, if any.
        active = next((n for n in space.nodes if n.select), None)
        if active is None:
            layout.label(text="No selection", icon='INFO')
            return

        layout.prop(active, "name")
        layout.prop(active, "type")

        col = layout.column(align=True)
        col.prop(active, "position")
        col.prop(active, "size")

        layout.prop(active, "rotation")
        layout.prop(active, "corner_radius")
        layout.prop(active, "fill_color")
        layout.prop(active, "stroke_color")
        layout.prop(active, "stroke_width")
        layout.prop(active, "opacity")


classes = (
    UIDESIGN_HT_header,
    UIDESIGN_MT_editor_menus,
    UIDESIGN_MT_view,
    UIDESIGN_MT_select,
    UIDESIGN_MT_add,
    UIDESIGN_MT_edit,
    UIDESIGN_PT_view,
    UIDESIGN_PT_layers,
    UIDESIGN_PT_properties,
)


if __name__ == "__main__":  # only for live edit.
    from bpy.utils import register_class
    for cls in classes:
        register_class(cls)
