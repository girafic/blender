/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spuidesign
 *
 * Space type registration and per-region callbacks for the 2D UI/UX design
 * editor. The editor presents an infinite, zoom-able artboard intended for
 * assembling user interfaces - similar in spirit to Figma or Penpot, but
 * fully native to Blender.
 *
 * The design data (frames, shapes, text) lives inline on the #SpaceUIDesign
 * struct so the editor can be exercised end-to-end without touching the
 * ID-block subsystem. Promoting the document to a real ID-block (`ID_UI`) is
 * tracked as a follow-up.
 */

#include <cstdio>
#include <cstring>

#include "DNA_space_types.h"

#include "MEM_guardedalloc.h"

#include "BLI_listbase.h"
#include "BLI_math_base.h"
#include "BLI_rect.h"
#include "BLI_string_utf8.h"
#include "BLI_utildefines.h"

#include "BKE_context.hh"
#include "BKE_screen.hh"

#include "ED_screen.hh"
#include "ED_select_utils.hh"
#include "ED_space_api.hh"

#include "UI_interface_c.hh"
#include "UI_resources.hh"
#include "UI_view2d.hh"

#include "GPU_framebuffer.hh"
#include "GPU_immediate.hh"
#include "GPU_matrix.hh"
#include "GPU_shader.hh"
#include "GPU_shader_builtin.hh"
#include "GPU_state.hh"
#include "GPU_vertex_format.hh"

#include "RNA_access.hh"

#include "WM_api.hh"
#include "WM_keymap.hh"
#include "WM_types.hh"

#include "BLO_read_write.hh"

#include "uidesign_intern.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Default document
 * \{ */

namespace ed::uidesign {

void node_free(UIDesignNode *node)
{
  /* Recursively free children. */
  while (UIDesignNode *child = static_cast<UIDesignNode *>(BLI_pophead(&node->children))) {
    node_free(child);
  }
  if (node->type_data) {
    MEM_delete_void(node->type_data);
  }
  MEM_delete(node);
}

void document_init_default(SpaceUIDesign *suid)
{
  STRNCPY_UTF8(suid->doc_name, "Untitled");
  /* Empty document - the user adds nodes via operators. */
  BLI_listbase_clear(&suid->nodes);
}

void document_free(SpaceUIDesign *suid)
{
  while (UIDesignNode *node = static_cast<UIDesignNode *>(BLI_pophead(&suid->nodes))) {
    node_free(node);
  }
}

/** Recursively copy a node and all its children. */
static UIDesignNode *node_duplicate(const UIDesignNode *src)
{
  UIDesignNode *dst = MEM_new<UIDesignNode>(__func__, *src);
  /* Don't carry over previous list links. */
  dst->next = dst->prev = nullptr;
  BLI_listbase_clear(&dst->children);
  if (src->type_data) {
    /* Type-data layout is opaque; safe duplicate via MEM_dupalloc only if guardedalloc
     * tracks the size. For now type_data is unused (Phase 1 stores everything inline). */
    dst->type_data = MEM_dupalloc(src->type_data);
  }
  for (const UIDesignNode &src_child : src->children) {
    UIDesignNode *dst_child = node_duplicate(&src_child);
    BLI_addtail(&dst->children, dst_child);
  }
  return dst;
}

SpaceUIDesign *document_duplicate(const SpaceUIDesign *src)
{
  SpaceUIDesign *dst = MEM_new<SpaceUIDesign>(__func__, *src);
  dst->next = dst->prev = nullptr;
  BLI_listbase_clear(&dst->regionbase);
  BLI_listbase_clear(&dst->nodes);
  dst->runtime = nullptr;
  for (const UIDesignNode &src_node : src->nodes) {
    UIDesignNode *dst_node = node_duplicate(&src_node);
    BLI_addtail(&dst->nodes, dst_node);
  }
  return dst;
}

}  // namespace ed::uidesign

/** \} */

/* -------------------------------------------------------------------- */
/** \name Space callbacks
 * \{ */

static SpaceLink *uidesign_create(const ScrArea * /*area*/, const Scene * /*scene*/)
{
  SpaceUIDesign *suid = MEM_new<SpaceUIDesign>("init uidesign");
  suid->spacetype = SPACE_UIDESIGN;
  suid->flag = UI_DESIGN_SPACE_SHOW_GRID | UI_DESIGN_SPACE_SHOW_RULERS;
  suid->grid_spacing = 8.0f;
  suid->grid_subdivisions = 8;

  ed::uidesign::document_init_default(suid);

  /* Header. */
  ARegion *region = BKE_area_region_new();
  BLI_addtail(&suid->regionbase, region);
  region->regiontype = RGN_TYPE_HEADER;
  region->alignment = (U.uiflag & USER_HEADER_BOTTOM) ? RGN_ALIGN_BOTTOM : RGN_ALIGN_TOP;

  /* Right side panel (properties). */
  region = BKE_area_region_new();
  BLI_addtail(&suid->regionbase, region);
  region->regiontype = RGN_TYPE_UI;
  region->alignment = RGN_ALIGN_RIGHT;

  /* Left toolbar. */
  region = BKE_area_region_new();
  BLI_addtail(&suid->regionbase, region);
  region->regiontype = RGN_TYPE_TOOLS;
  region->alignment = RGN_ALIGN_LEFT;

  /* Main canvas region. */
  region = BKE_area_region_new();
  BLI_addtail(&suid->regionbase, region);
  region->regiontype = RGN_TYPE_WINDOW;

  /* Reasonable default canvas window in the centre of the View2D space. */
  region->v2d.tot.xmin = -1024.0f;
  region->v2d.tot.ymin = -1024.0f;
  region->v2d.tot.xmax = 1024.0f;
  region->v2d.tot.ymax = 1024.0f;
  region->v2d.cur = region->v2d.tot;

  region->v2d.min[0] = 1.0f;
  region->v2d.min[1] = 1.0f;
  region->v2d.max[0] = 32000.0f;
  region->v2d.max[1] = 32000.0f;

  region->v2d.minzoom = 0.05f;
  region->v2d.maxzoom = 32.0f;

  region->v2d.scroll = (V2D_SCROLL_RIGHT | V2D_SCROLL_BOTTOM);
  region->v2d.keepzoom = V2D_LIMITZOOM | V2D_KEEPASPECT;
  region->v2d.keeptot = eView2D_KeepTot{};

  return reinterpret_cast<SpaceLink *>(suid);
}

static void uidesign_free(SpaceLink *sl)
{
  SpaceUIDesign *suid = reinterpret_cast<SpaceUIDesign *>(sl);
  ed::uidesign::document_free(suid);
  MEM_delete(suid->runtime);
  suid->runtime = nullptr;
}

static void uidesign_init(wmWindowManager * /*wm*/, ScrArea * /*area*/) {}

static SpaceLink *uidesign_duplicate(SpaceLink *sl)
{
  return reinterpret_cast<SpaceLink *>(
      ed::uidesign::document_duplicate(reinterpret_cast<SpaceUIDesign *>(sl)));
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Main region (canvas)
 * \{ */

static void uidesign_main_region_init(wmWindowManager *wm, ARegion *region)
{
  ui::view2d_region_reinit(&region->v2d, ui::V2D_COMMONVIEW_CUSTOM, region->winx, region->winy);

  wmKeyMap *keymap = WM_keymap_ensure(
      wm->runtime->defaultconf, "UI Design Editor", SPACE_UIDESIGN, RGN_TYPE_WINDOW);
  WM_event_add_keymap_handler_v2d_mask(&region->runtime->handlers, keymap);
}

/**
 * Draw the alternating major / minor grid for the canvas in view2d coordinates.
 * Uses immediate-mode line drawing - this is a Phase 1 placeholder; a polyline
 * shader pass with proper anti-aliasing comes in a follow-up.
 */
static void uidesign_draw_grid(const SpaceUIDesign *suid, const View2D *v2d)
{
  if ((suid->flag & UI_DESIGN_SPACE_SHOW_GRID) == 0) {
    return;
  }
  if (suid->grid_spacing <= 0.0f) {
    return;
  }

  const float minor_step = suid->grid_spacing;
  const int subdivisions = max_ii(suid->grid_subdivisions, 1);
  const float major_step = minor_step * float(subdivisions);

  /* Don't draw a sea of lines when zoomed way out: skip minor grid below a few pixels. */
  const float pixels_per_unit_x = float(v2d->mask.xmax - v2d->mask.xmin) /
                                  BLI_rctf_size_x(&v2d->cur);
  const bool draw_minor = (minor_step * pixels_per_unit_x) > 4.0f;

  GPUVertFormat *format = immVertexFormat();
  uint pos = GPU_vertformat_attr_add(format, "pos", gpu::VertAttrType::SFLOAT_32_32);

  GPU_blend(GPU_BLEND_ALPHA);
  immBindBuiltinProgram(GPU_SHADER_3D_UNIFORM_COLOR);

  auto draw_grid_at = [&](float step, float color[4]) {
    immUniformColor4fv(color);

    const float xmin = floorf(v2d->cur.xmin / step) * step;
    const float xmax = ceilf(v2d->cur.xmax / step) * step;
    const float ymin = floorf(v2d->cur.ymin / step) * step;
    const float ymax = ceilf(v2d->cur.ymax / step) * step;

    /* Cap line counts - if we're zoomed out, the minor grid is already culled,
     * but stay defensive in case very small spacing values are configured. */
    const int max_lines = 4096;
    int total_lines = int(((xmax - xmin) / step) + ((ymax - ymin) / step)) + 4;
    if (total_lines > max_lines) {
      return;
    }

    immBegin(GPU_PRIM_LINES, total_lines * 2);
    for (float x = xmin; x <= xmax; x += step) {
      immVertex2f(pos, x, v2d->cur.ymin);
      immVertex2f(pos, x, v2d->cur.ymax);
    }
    for (float y = ymin; y <= ymax; y += step) {
      immVertex2f(pos, v2d->cur.xmin, y);
      immVertex2f(pos, v2d->cur.xmax, y);
    }
    immEnd();
  };

  if (draw_minor) {
    float minor_color[4] = {1.0f, 1.0f, 1.0f, 0.04f};
    draw_grid_at(minor_step, minor_color);
  }
  float major_color[4] = {1.0f, 1.0f, 1.0f, 0.10f};
  draw_grid_at(major_step, major_color);

  /* Origin axes - bright reference lines through (0,0). */
  float axis_color[4] = {1.0f, 1.0f, 1.0f, 0.25f};
  immUniformColor4fv(axis_color);
  immBegin(GPU_PRIM_LINES, 4);
  immVertex2f(pos, 0.0f, v2d->cur.ymin);
  immVertex2f(pos, 0.0f, v2d->cur.ymax);
  immVertex2f(pos, v2d->cur.xmin, 0.0f);
  immVertex2f(pos, v2d->cur.xmax, 0.0f);
  immEnd();

  immUnbindProgram();
  GPU_blend(GPU_BLEND_NONE);
}

/**
 * Phase 1 node draw: solid filled rectangles only. Per-corner radii, vector
 * shapes, text and strokes are deferred to the SDF / polyline shader pass that
 * lands with the operator that creates them.
 */
static void uidesign_draw_node(const UIDesignNode *node)
{
  if (node->flag & UI_DESIGN_NODE_HIDDEN) {
    return;
  }

  GPU_matrix_push();
  GPU_matrix_translate_2f(node->position[0], node->position[1]);
  if (node->rotation != 0.0f) {
    GPU_matrix_rotate_2d(node->rotation * (180.0f / float(M_PI)));
  }

  if (ELEM(node->type,
           UI_DESIGN_NODE_FRAME,
           UI_DESIGN_NODE_RECT,
           UI_DESIGN_NODE_GROUP,
           UI_DESIGN_NODE_TEXT))
  {
    GPUVertFormat *format = immVertexFormat();
    uint pos = GPU_vertformat_attr_add(format, "pos", gpu::VertAttrType::SFLOAT_32_32);

    GPU_blend(GPU_BLEND_ALPHA);
    immBindBuiltinProgram(GPU_SHADER_3D_UNIFORM_COLOR);

    float color[4] = {node->fill_color[0],
                      node->fill_color[1],
                      node->fill_color[2],
                      node->fill_color[3] * node->opacity};
    immUniformColor4fv(color);

    immBegin(GPU_PRIM_TRI_FAN, 4);
    immVertex2f(pos, 0.0f, 0.0f);
    immVertex2f(pos, node->size[0], 0.0f);
    immVertex2f(pos, node->size[0], node->size[1]);
    immVertex2f(pos, 0.0f, node->size[1]);
    immEnd();

    if (node->flag & UI_DESIGN_NODE_SELECTED) {
      float sel[4] = {0.0f, 0.6f, 1.0f, 1.0f};
      immUniformColor4fv(sel);
      immBegin(GPU_PRIM_LINE_LOOP, 4);
      immVertex2f(pos, 0.0f, 0.0f);
      immVertex2f(pos, node->size[0], 0.0f);
      immVertex2f(pos, node->size[0], node->size[1]);
      immVertex2f(pos, 0.0f, node->size[1]);
      immEnd();
    }

    immUnbindProgram();
    GPU_blend(GPU_BLEND_NONE);
  }

  /* Recurse into children for FRAME/GROUP. */
  for (const UIDesignNode &child : node->children) {
    uidesign_draw_node(&child);
  }

  GPU_matrix_pop();
}

namespace ed::uidesign {

void main_region_draw(const bContext *C, ARegion *region)
{
  const SpaceUIDesign *suid = CTX_wm_space_uidesign(C);
  if (!suid) {
    return;
  }
  View2D *v2d = &region->v2d;

  /* Background. */
  GPU_clear_color(suid->background_color[0],
                  suid->background_color[1],
                  suid->background_color[2],
                  suid->background_color[3]);

  ui::view2d_view_ortho(v2d);

  uidesign_draw_grid(suid, v2d);

  for (const UIDesignNode &node : suid->nodes) {
    uidesign_draw_node(&node);
  }

  ui::view2d_view_restore(C);
  ui::view2d_scrollers_draw(v2d, nullptr);
}

}  // namespace ed::uidesign

static void uidesign_main_region_draw(const bContext *C, ARegion *region)
{
  ed::uidesign::main_region_draw(C, region);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Header / sidebar / toolbar regions
 * \{ */

static void uidesign_header_region_init(wmWindowManager * /*wm*/, ARegion *region)
{
  ED_region_header_init(region);
}

static void uidesign_header_region_draw(const bContext *C, ARegion *region)
{
  ED_region_header(C, region);
}

static void uidesign_buttons_region_init(wmWindowManager *wm, ARegion *region)
{
  wmKeyMap *keymap;
  ED_region_panels_init(wm, region);

  keymap = WM_keymap_ensure(
      wm->runtime->defaultconf, "UI Design Editor", SPACE_UIDESIGN, RGN_TYPE_WINDOW);
  WM_event_add_keymap_handler(&region->runtime->handlers, keymap);
}

static void uidesign_buttons_region_draw(const bContext *C, ARegion *region)
{
  ED_region_panels(C, region);
}

static void uidesign_tools_region_init(wmWindowManager *wm, ARegion *region)
{
  wmKeyMap *keymap;
  ED_region_panels_init(wm, region);

  keymap = WM_keymap_ensure(
      wm->runtime->defaultconf, "UI Design Editor", SPACE_UIDESIGN, RGN_TYPE_WINDOW);
  WM_event_add_keymap_handler(&region->runtime->handlers, keymap);
}

static void uidesign_tools_region_draw(const bContext *C, ARegion *region)
{
  ED_region_panels(C, region);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Listener / file IO
 * \{ */

static void uidesign_main_region_listener(const wmRegionListenerParams *params)
{
  ARegion *region = params->region;
  const wmNotifier *wmn = params->notifier;

  switch (wmn->category) {
    case NC_SPACE:
      if (wmn->data == ND_SPACE_UIDESIGN) {
        ED_region_tag_redraw(region);
      }
      break;
    case NC_SCREEN:
      if (ELEM(wmn->data, ND_LAYOUTSET, ND_LAYER)) {
        ED_region_tag_redraw(region);
      }
      break;
  }
}

static void uidesign_buttons_region_listener(const wmRegionListenerParams *params)
{
  ARegion *region = params->region;
  const wmNotifier *wmn = params->notifier;

  if (wmn->category == NC_SPACE && wmn->data == ND_SPACE_UIDESIGN) {
    ED_region_tag_redraw(region);
  }
}

/** Recursively serialize a node's children + payload. */
static void uidesign_blend_write_node(BlendWriter *writer, const UIDesignNode *node)
{
  writer->write_struct(node);
  for (const UIDesignNode &child : node->children) {
    uidesign_blend_write_node(writer, &child);
  }
}

static void uidesign_space_blend_write(BlendWriter *writer, SpaceLink *sl)
{
  SpaceUIDesign *suid = reinterpret_cast<SpaceUIDesign *>(sl);

  /* Reset runtime fields that must not persist. */
  ed::uidesign::SpaceUIDesign_Runtime *rt = suid->runtime;
  suid->runtime = nullptr;

  writer->write_struct_cast<SpaceUIDesign>(sl);

  for (const UIDesignNode &node : suid->nodes) {
    uidesign_blend_write_node(writer, &node);
  }

  /* Restore runtime so live operation continues normally after Save As. */
  suid->runtime = rt;
}

static void uidesign_blend_read_node(BlendDataReader *reader, UIDesignNode *node)
{
  BLO_read_struct_list(reader, UIDesignNode, &node->children);
  for (UIDesignNode &child : node->children) {
    uidesign_blend_read_node(reader, &child);
  }
  /* type_data is not written/read in Phase 1 - clear to avoid dangling pointer. */
  node->type_data = nullptr;
}

static void uidesign_blend_read_data(BlendDataReader *reader, SpaceLink *sl)
{
  SpaceUIDesign *suid = reinterpret_cast<SpaceUIDesign *>(sl);

  BLO_read_struct_list(reader, UIDesignNode, &suid->nodes);
  for (UIDesignNode &node : suid->nodes) {
    uidesign_blend_read_node(reader, &node);
  }
  suid->runtime = nullptr;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Operators / keymap
 *
 * Operator implementations live in `uidesign_ops.cc`. The hook here registers
 * the `wmOperatorType` entries with the WM and wires the default keymap.
 * \{ */

static void uidesign_operatortypes()
{
  /* Add. */
  WM_operatortype_append(UIDESIGN_OT_rectangle_add);
  WM_operatortype_append(UIDESIGN_OT_ellipse_add);
  WM_operatortype_append(UIDESIGN_OT_frame_add);
  /* Selection. */
  WM_operatortype_append(UIDESIGN_OT_select);
  WM_operatortype_append(UIDESIGN_OT_select_all);
  WM_operatortype_append(UIDESIGN_OT_select_box);
  /* Transform. */
  WM_operatortype_append(UIDESIGN_OT_translate);
  /* Edit. */
  WM_operatortype_append(UIDESIGN_OT_delete);
}

static void uidesign_keymap(wmKeyConfig *keyconf)
{
  /* Editor-wide keymap (also covers the canvas region via the space-type id). */
  wmKeyMap *keymap = WM_keymap_ensure(
      keyconf, "UI Design Editor", SPACE_UIDESIGN, RGN_TYPE_WINDOW);

  using P = KeyMapItem_Params;

  /* Click - select. */
  P click{LEFTMOUSE, KM_CLICK, 0, 0, 0};
  WM_keymap_add_item(keymap, "UIDESIGN_OT_select", &click);

  /* Shift-click - extend select. */
  P shift_click{LEFTMOUSE, KM_CLICK, KM_SHIFT, 0, 0};
  wmKeyMapItem *kmi = WM_keymap_add_item(keymap, "UIDESIGN_OT_select", &shift_click);
  RNA_boolean_set(kmi->ptr, "extend", true);

  /* Box select with B-key. */
  P bkey{EVT_BKEY, KM_PRESS, 0, 0, 0};
  WM_keymap_add_item(keymap, "UIDESIGN_OT_select_box", &bkey);

  /* (De)select all (A / Alt-A / Ctrl-I). */
  P akey{EVT_AKEY, KM_PRESS, 0, 0, 0};
  kmi = WM_keymap_add_item(keymap, "UIDESIGN_OT_select_all", &akey);
  RNA_enum_set(kmi->ptr, "action", SEL_TOGGLE);

  P alt_akey{EVT_AKEY, KM_PRESS, KM_ALT, 0, 0};
  kmi = WM_keymap_add_item(keymap, "UIDESIGN_OT_select_all", &alt_akey);
  RNA_enum_set(kmi->ptr, "action", SEL_DESELECT);

  P ctrl_ikey{EVT_IKEY, KM_PRESS, KM_CTRL, 0, 0};
  kmi = WM_keymap_add_item(keymap, "UIDESIGN_OT_select_all", &ctrl_ikey);
  RNA_enum_set(kmi->ptr, "action", SEL_INVERT);

  /* Move (G), delete (X / Delete). */
  P gkey{EVT_GKEY, KM_PRESS, 0, 0, 0};
  WM_keymap_add_item(keymap, "UIDESIGN_OT_translate", &gkey);

  P xkey{EVT_XKEY, KM_PRESS, 0, 0, 0};
  WM_keymap_add_item(keymap, "UIDESIGN_OT_delete", &xkey);

  P delkey{EVT_DELKEY, KM_PRESS, 0, 0, 0};
  WM_keymap_add_item(keymap, "UIDESIGN_OT_delete", &delkey);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Registration
 * \{ */

void ED_spacetype_uidesign()
{
  std::unique_ptr<SpaceType> st = std::make_unique<SpaceType>();
  ARegionType *art;

  st->spaceid = SPACE_UIDESIGN;
  STRNCPY_UTF8(st->name, "UI Design");

  st->create = uidesign_create;
  st->free = uidesign_free;
  st->init = uidesign_init;
  st->duplicate = uidesign_duplicate;
  st->operatortypes = uidesign_operatortypes;
  st->keymap = uidesign_keymap;
  st->blend_read_data = uidesign_blend_read_data;
  st->blend_write = uidesign_space_blend_write;

  /* Main canvas region. */
  art = MEM_new_zeroed<ARegionType>("spacetype uidesign main region");
  art->regionid = RGN_TYPE_WINDOW;
  art->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_TOOL | ED_KEYMAP_VIEW2D | ED_KEYMAP_FRAMES;
  art->init = uidesign_main_region_init;
  art->draw = uidesign_main_region_draw;
  art->listener = uidesign_main_region_listener;
  BLI_addhead(&st->regiontypes, art);

  /* Header. */
  art = MEM_new_zeroed<ARegionType>("spacetype uidesign header region");
  art->regionid = RGN_TYPE_HEADER;
  art->prefsizey = HEADERY;
  art->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_VIEW2D | ED_KEYMAP_HEADER;
  art->init = uidesign_header_region_init;
  art->draw = uidesign_header_region_draw;
  BLI_addhead(&st->regiontypes, art);

  /* Right side panel. */
  art = MEM_new_zeroed<ARegionType>("spacetype uidesign buttons region");
  art->regionid = RGN_TYPE_UI;
  art->prefsizex = UI_SIDEBAR_PANEL_WIDTH;
  art->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_FRAMES;
  art->listener = uidesign_buttons_region_listener;
  art->snap_size = ED_region_generic_panel_region_snap_size;
  art->init = uidesign_buttons_region_init;
  art->draw = uidesign_buttons_region_draw;
  BLI_addhead(&st->regiontypes, art);

  /* Left toolbar. */
  art = MEM_new_zeroed<ARegionType>("spacetype uidesign tools region");
  art->regionid = RGN_TYPE_TOOLS;
  art->prefsizex = int(UI_TOOLBAR_WIDTH);
  art->prefsizey = 50;
  art->keymapflag = ED_KEYMAP_UI | ED_KEYMAP_FRAMES;
  art->listener = uidesign_buttons_region_listener;
  art->message_subscribe = ED_region_generic_tools_region_message_subscribe;
  art->snap_size = ED_region_generic_tools_region_snap_size;
  art->init = uidesign_tools_region_init;
  art->draw = uidesign_tools_region_draw;
  BLI_addhead(&st->regiontypes, art);

  BKE_spacetype_register(std::move(st));
}

/** \} */

}  // namespace blender
