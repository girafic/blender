/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spuidesign
 *
 * Operators for the 2D UI/UX design editor (Phase 2):
 *
 * - Add: rectangle, ellipse, frame (modal click-drag with overlay preview)
 * - Selection: click, select-all toggle, box select
 * - Transform: translate (modal grab)
 * - Delete
 *
 * The modal pattern follows the existing convention in `editmesh_loopcut.cc` /
 * `curves_draw.cc`: `invoke()` allocates `customdata`, installs a region overlay
 * via `ED_region_draw_cb_activate`, registers a modal handler and returns
 * #OPERATOR_RUNNING_MODAL. `modal()` updates the customdata and tags a redraw;
 * `LEFTMOUSE` release commits, `ESC`/`RIGHTMOUSE` cancels.
 */

#include <cmath>

#include "DNA_space_types.h"
#include "DNA_windowmanager_enums.h"

#include "MEM_guardedalloc.h"

#include "BLI_listbase.h"
#include "BLI_math_base.h"
#include "BLI_math_vector.h"
#include "BLI_math_vector_types.hh"
#include "BLI_rect.h"
#include "BLI_string_utf8.h"
#include "BLI_utildefines.h"
#include "BLI_vector.hh"

#include "BKE_context.hh"

#include "ED_screen.hh"
#include "ED_select_utils.hh"
#include "ED_space_api.hh"

#include "UI_view2d.hh"

#include "GPU_immediate.hh"
#include "GPU_matrix.hh"
#include "GPU_shader_builtin.hh"
#include "GPU_state.hh"
#include "GPU_vertex_format.hh"

#include "WM_api.hh"
#include "WM_types.hh"

#include "RNA_access.hh"
#include "RNA_define.hh"

#include "uidesign_intern.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Helpers
 * \{ */

namespace ed::uidesign {

void deselect_all(SpaceUIDesign *suid)
{
  for (UIDesignNode &node : suid->nodes) {
    node.flag &= ~UI_DESIGN_NODE_SELECTED;
  }
}

UIDesignNode *node_at_point(SpaceUIDesign *suid, const float pt[2])
{
  /* Walk last-to-first so the topmost (last drawn) hit wins. */
  UIDesignNode *hit = nullptr;
  for (UIDesignNode &node : suid->nodes) {
    if (node.flag & UI_DESIGN_NODE_HIDDEN) {
      continue;
    }
    /* Phase 2: axis-aligned hit only (rotation ignored). */
    const float x0 = node.position[0];
    const float y0 = node.position[1];
    const float x1 = x0 + node.size[0];
    const float y1 = y0 + node.size[1];
    if (pt[0] >= x0 && pt[0] <= x1 && pt[1] >= y0 && pt[1] <= y1) {
      hit = &node;
    }
  }
  return hit;
}

}  // namespace ed::uidesign

/** Convert a region-local mouse coordinate into canvas (View2D) coordinates. */
static void region_to_canvas(const ARegion *region, const int mval[2], float r_pt[2])
{
  ui::view2d_region_to_view(&region->v2d, mval[0], mval[1], &r_pt[0], &r_pt[1]);
}

static SpaceUIDesign *space_uidesign(bContext *C)
{
  return CTX_wm_space_uidesign(C);
}

/** Generic poll used by every operator in this file. */
static bool uidesign_poll(bContext *C)
{
  return space_uidesign(C) != nullptr;
}

static void notify_changed(bContext *C)
{
  WM_event_add_notifier(C, NC_SPACE | ND_SPACE_UIDESIGN, nullptr);
}

/** Construct a fresh node with sane defaults. Caller adds it to a parent list. */
static UIDesignNode *node_new(eUIDesignNodeType type, const char *default_name)
{
  UIDesignNode *node = MEM_new<UIDesignNode>(__func__);
  node->type = int8_t(type);
  STRNCPY_UTF8(node->name, default_name);
  return node;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Modal create operators (rectangle / ellipse / frame)
 *
 * The three "add" operators share the same modal lifecycle - they only differ
 * in the resulting node type and default look. A small struct captures the
 * per-instance state.
 * \{ */

struct UIDesignAddData {
  /** Anchor point in canvas space (where left-mouse went down). */
  float start[2];
  /** Current cursor position in canvas space. */
  float current[2];
  /** Region the operator is bound to (used for redraw + overlay removal). */
  ARegion *region;
  /** Handle returned by ED_region_draw_cb_activate, freed on exit. */
  void *draw_handle;
  /** Resulting node type. */
  eUIDesignNodeType node_type;
  /** Default fill color used for the preview overlay. */
  float preview_color[4];
};

/**
 * Region overlay: filled rectangle + outline showing the in-progress shape.
 *
 * The bContext provided by the region_draw_cb is what view2d_view_restore needs
 * to pop its modelview matrix back to pixel space cleanly.
 */
static void uidesign_add_draw_preview(const bContext *C, ARegion *region, void *user_data)
{
  wmOperator *op = static_cast<wmOperator *>(user_data);
  if (!op || !op->customdata) {
    return;
  }
  const UIDesignAddData *data = static_cast<const UIDesignAddData *>(op->customdata);

  const float xmin = std::min(data->start[0], data->current[0]);
  const float ymin = std::min(data->start[1], data->current[1]);
  const float xmax = std::max(data->start[0], data->current[0]);
  const float ymax = std::max(data->start[1], data->current[1]);

  ui::view2d_view_ortho(&region->v2d);

  GPUVertFormat *format = immVertexFormat();
  uint pos = GPU_vertformat_attr_add(format, "pos", gpu::VertAttrType::SFLOAT_32_32);

  GPU_blend(GPU_BLEND_ALPHA);
  immBindBuiltinProgram(GPU_SHADER_3D_UNIFORM_COLOR);

  float fill[4] = {data->preview_color[0],
                   data->preview_color[1],
                   data->preview_color[2],
                   data->preview_color[3] * 0.4f};
  immUniformColor4fv(fill);
  immBegin(GPU_PRIM_TRI_FAN, 4);
  immVertex2f(pos, xmin, ymin);
  immVertex2f(pos, xmax, ymin);
  immVertex2f(pos, xmax, ymax);
  immVertex2f(pos, xmin, ymax);
  immEnd();

  float outline[4] = {1.0f, 1.0f, 1.0f, 0.9f};
  immUniformColor4fv(outline);
  immBegin(GPU_PRIM_LINE_LOOP, 4);
  immVertex2f(pos, xmin, ymin);
  immVertex2f(pos, xmax, ymin);
  immVertex2f(pos, xmax, ymax);
  immVertex2f(pos, xmin, ymax);
  immEnd();

  immUnbindProgram();
  GPU_blend(GPU_BLEND_NONE);

  ui::view2d_view_restore(C);
}

static void uidesign_add_exit(bContext *C, wmOperator *op)
{
  UIDesignAddData *data = static_cast<UIDesignAddData *>(op->customdata);
  if (!data) {
    return;
  }
  if (data->draw_handle && data->region) {
    ED_region_draw_cb_exit(data->region->runtime->type, data->draw_handle);
  }
  if (data->region) {
    ED_region_tag_redraw(data->region);
  }
  WM_cursor_modal_restore(CTX_wm_window(C));
  MEM_delete(data);
  op->customdata = nullptr;
}

static wmOperatorStatus uidesign_add_invoke(bContext *C,
                                            wmOperator *op,
                                            const wmEvent *event,
                                            const eUIDesignNodeType node_type,
                                            const float preview_color[4])
{
  ARegion *region = CTX_wm_region(C);
  if (!region) {
    return OPERATOR_CANCELLED;
  }

  UIDesignAddData *data = MEM_new<UIDesignAddData>(__func__);
  data->region = region;
  data->node_type = node_type;
  copy_v4_v4(data->preview_color, preview_color);
  region_to_canvas(region, event->mval, data->start);
  copy_v2_v2(data->current, data->start);

  data->draw_handle = ED_region_draw_cb_activate(
      region->runtime->type, uidesign_add_draw_preview, op, REGION_DRAW_POST_VIEW);

  op->customdata = data;

  WM_cursor_modal_set(CTX_wm_window(C), WM_CURSOR_CROSS);
  WM_event_add_modal_handler(C, op);
  ED_region_tag_redraw(region);
  return OPERATOR_RUNNING_MODAL;
}

/** Commit: append a new node to the document. */
static void uidesign_add_finalize(bContext *C, wmOperator *op)
{
  SpaceUIDesign *suid = space_uidesign(C);
  UIDesignAddData *data = static_cast<UIDesignAddData *>(op->customdata);
  if (!suid || !data) {
    return;
  }

  const float xmin = std::min(data->start[0], data->current[0]);
  const float ymin = std::min(data->start[1], data->current[1]);
  const float xmax = std::max(data->start[0], data->current[0]);
  const float ymax = std::max(data->start[1], data->current[1]);

  /* Reject zero-area placements - usually a stray click. */
  if ((xmax - xmin) < 1.0f || (ymax - ymin) < 1.0f) {
    return;
  }

  const char *default_name = nullptr;
  switch (data->node_type) {
    case UI_DESIGN_NODE_FRAME:
      default_name = "Frame";
      break;
    case UI_DESIGN_NODE_ELLIPSE:
      default_name = "Ellipse";
      break;
    case UI_DESIGN_NODE_RECT:
    default:
      default_name = "Rectangle";
      break;
  }

  UIDesignNode *node = node_new(data->node_type, default_name);
  node->position[0] = xmin;
  node->position[1] = ymin;
  node->size[0] = xmax - xmin;
  node->size[1] = ymax - ymin;
  copy_v4_v4(node->fill_color, data->preview_color);

  /* Frames default to clipping their children. */
  if (data->node_type == UI_DESIGN_NODE_FRAME) {
    node->flag |= UI_DESIGN_NODE_CLIP_CHILDREN;
  }

  ed::uidesign::deselect_all(suid);
  node->flag |= UI_DESIGN_NODE_SELECTED;
  BLI_addtail(&suid->nodes, node);
}

static wmOperatorStatus uidesign_add_modal(bContext *C, wmOperator *op, const wmEvent *event)
{
  UIDesignAddData *data = static_cast<UIDesignAddData *>(op->customdata);
  ARegion *region = CTX_wm_region(C);

  if (!data) {
    return OPERATOR_CANCELLED;
  }

  switch (event->type) {
    case MOUSEMOVE:
      region_to_canvas(region, event->mval, data->current);
      ED_region_tag_redraw(region);
      return OPERATOR_RUNNING_MODAL;

    case LEFTMOUSE:
      if (event->val == KM_RELEASE) {
        uidesign_add_finalize(C, op);
        uidesign_add_exit(C, op);
        notify_changed(C);
        return OPERATOR_FINISHED;
      }
      break;

    case EVT_ESCKEY:
    case RIGHTMOUSE:
      uidesign_add_exit(C, op);
      return OPERATOR_CANCELLED;

    default:
      break;
  }
  return OPERATOR_RUNNING_MODAL;
}

static void uidesign_add_cancel(bContext *C, wmOperator *op)
{
  uidesign_add_exit(C, op);
}

/* -- Rectangle -- */

static wmOperatorStatus uidesign_rectangle_add_invoke(bContext *C,
                                                      wmOperator *op,
                                                      const wmEvent *event)
{
  const float color[4] = {0.85f, 0.85f, 0.85f, 1.0f};
  return uidesign_add_invoke(C, op, event, UI_DESIGN_NODE_RECT, color);
}

void UIDESIGN_OT_rectangle_add(wmOperatorType *ot)
{
  ot->name = "Add Rectangle";
  ot->idname = "UIDESIGN_OT_rectangle_add";
  ot->description = "Click and drag to add a rectangle to the canvas";

  ot->invoke = uidesign_rectangle_add_invoke;
  ot->modal = uidesign_add_modal;
  ot->cancel = uidesign_add_cancel;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO | OPTYPE_BLOCKING;
}

/* -- Ellipse -- */

static wmOperatorStatus uidesign_ellipse_add_invoke(bContext *C,
                                                    wmOperator *op,
                                                    const wmEvent *event)
{
  const float color[4] = {0.7f, 0.85f, 1.0f, 1.0f};
  return uidesign_add_invoke(C, op, event, UI_DESIGN_NODE_ELLIPSE, color);
}

void UIDESIGN_OT_ellipse_add(wmOperatorType *ot)
{
  ot->name = "Add Ellipse";
  ot->idname = "UIDESIGN_OT_ellipse_add";
  ot->description = "Click and drag to add an ellipse to the canvas";

  ot->invoke = uidesign_ellipse_add_invoke;
  ot->modal = uidesign_add_modal;
  ot->cancel = uidesign_add_cancel;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO | OPTYPE_BLOCKING;
}

/* -- Frame -- */

static wmOperatorStatus uidesign_frame_add_invoke(bContext *C,
                                                  wmOperator *op,
                                                  const wmEvent *event)
{
  const float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  return uidesign_add_invoke(C, op, event, UI_DESIGN_NODE_FRAME, color);
}

void UIDESIGN_OT_frame_add(wmOperatorType *ot)
{
  ot->name = "Add Frame";
  ot->idname = "UIDESIGN_OT_frame_add";
  ot->description = "Click and drag to add a frame container to the canvas";

  ot->invoke = uidesign_frame_add_invoke;
  ot->modal = uidesign_add_modal;
  ot->cancel = uidesign_add_cancel;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO | OPTYPE_BLOCKING;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Selection
 * \{ */

static wmOperatorStatus uidesign_select_exec(bContext *C, wmOperator *op)
{
  SpaceUIDesign *suid = space_uidesign(C);
  ARegion *region = CTX_wm_region(C);
  if (!suid || !region) {
    return OPERATOR_CANCELLED;
  }

  const bool extend = RNA_boolean_get(op->ptr, "extend");
  const bool deselect_all_before = RNA_boolean_get(op->ptr, "deselect_all");

  int loc[2];
  loc[0] = RNA_int_get(op->ptr, "location_x");
  loc[1] = RNA_int_get(op->ptr, "location_y");

  float pt[2];
  region_to_canvas(region, loc, pt);

  UIDesignNode *hit = ed::uidesign::node_at_point(suid, pt);

  if (!extend) {
    ed::uidesign::deselect_all(suid);
  }

  if (hit) {
    if (extend && (hit->flag & UI_DESIGN_NODE_SELECTED)) {
      hit->flag &= ~UI_DESIGN_NODE_SELECTED;
    }
    else {
      hit->flag |= UI_DESIGN_NODE_SELECTED;
    }
  }
  else if (!extend && deselect_all_before) {
    /* Already cleared above, nothing more to do. */
  }

  notify_changed(C);
  return OPERATOR_FINISHED;
}

static wmOperatorStatus uidesign_select_invoke(bContext *C,
                                               wmOperator *op,
                                               const wmEvent *event)
{
  RNA_int_set(op->ptr, "location_x", event->mval[0]);
  RNA_int_set(op->ptr, "location_y", event->mval[1]);
  return uidesign_select_exec(C, op);
}

void UIDESIGN_OT_select(wmOperatorType *ot)
{
  ot->name = "Select";
  ot->idname = "UIDESIGN_OT_select";
  ot->description = "Select a node on the canvas";

  ot->invoke = uidesign_select_invoke;
  ot->exec = uidesign_select_exec;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  PropertyRNA *prop;
  prop = RNA_def_boolean(
      ot->srna, "extend", false, "Extend", "Extend selection instead of replacing it");
  RNA_def_property_flag(prop, PROP_SKIP_SAVE);
  prop = RNA_def_boolean(ot->srna,
                         "deselect_all",
                         true,
                         "Deselect On Nothing",
                         "Deselect when clicking on empty canvas");
  RNA_def_property_flag(prop, PROP_SKIP_SAVE);
  prop = RNA_def_int(
      ot->srna, "location_x", 0, INT_MIN, INT_MAX, "X", "", INT_MIN, INT_MAX);
  RNA_def_property_flag(prop, PROP_HIDDEN | PROP_SKIP_SAVE);
  prop = RNA_def_int(
      ot->srna, "location_y", 0, INT_MIN, INT_MAX, "Y", "", INT_MIN, INT_MAX);
  RNA_def_property_flag(prop, PROP_HIDDEN | PROP_SKIP_SAVE);
}

static wmOperatorStatus uidesign_select_all_exec(bContext *C, wmOperator *op)
{
  SpaceUIDesign *suid = space_uidesign(C);
  if (!suid) {
    return OPERATOR_CANCELLED;
  }

  int action = RNA_enum_get(op->ptr, "action");

  /* Resolve TOGGLE based on whether anything is currently selected. */
  if (action == SEL_TOGGLE) {
    bool any_selected = false;
    for (UIDesignNode &node : suid->nodes) {
      if (node.flag & UI_DESIGN_NODE_SELECTED) {
        any_selected = true;
        break;
      }
    }
    action = any_selected ? SEL_DESELECT : SEL_SELECT;
  }

  for (UIDesignNode &node : suid->nodes) {
    switch (action) {
      case SEL_SELECT:
        node.flag |= UI_DESIGN_NODE_SELECTED;
        break;
      case SEL_DESELECT:
        node.flag &= ~UI_DESIGN_NODE_SELECTED;
        break;
      case SEL_INVERT:
        node.flag ^= UI_DESIGN_NODE_SELECTED;
        break;
    }
  }

  notify_changed(C);
  return OPERATOR_FINISHED;
}

void UIDESIGN_OT_select_all(wmOperatorType *ot)
{
  ot->name = "(De)select All";
  ot->idname = "UIDESIGN_OT_select_all";
  ot->description = "Select or deselect all nodes on the canvas";

  ot->exec = uidesign_select_all_exec;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  WM_operator_properties_select_all(ot);
}

static wmOperatorStatus uidesign_select_box_exec(bContext *C, wmOperator *op)
{
  SpaceUIDesign *suid = space_uidesign(C);
  ARegion *region = CTX_wm_region(C);
  if (!suid || !region) {
    return OPERATOR_CANCELLED;
  }

  rctf rectf;
  WM_operator_properties_border_to_rctf(op, &rectf);
  ui::view2d_region_to_view_rctf(&region->v2d, &rectf, &rectf);

  const eSelectOp sel_op = eSelectOp(RNA_enum_get(op->ptr, "mode"));
  const bool select = (sel_op != SEL_OP_SUB);
  if (SEL_OP_USE_PRE_DESELECT(sel_op)) {
    ed::uidesign::deselect_all(suid);
  }

  for (UIDesignNode &node : suid->nodes) {
    if (node.flag & UI_DESIGN_NODE_HIDDEN) {
      continue;
    }
    rctf node_rect;
    node_rect.xmin = node.position[0];
    node_rect.ymin = node.position[1];
    node_rect.xmax = node.position[0] + node.size[0];
    node_rect.ymax = node.position[1] + node.size[1];

    if (BLI_rctf_isect(&rectf, &node_rect, nullptr)) {
      if (select) {
        node.flag |= UI_DESIGN_NODE_SELECTED;
      }
      else {
        node.flag &= ~UI_DESIGN_NODE_SELECTED;
      }
    }
  }

  notify_changed(C);
  return OPERATOR_FINISHED;
}

void UIDESIGN_OT_select_box(wmOperatorType *ot)
{
  ot->name = "Box Select";
  ot->idname = "UIDESIGN_OT_select_box";
  ot->description = "Drag a rectangle to select nodes on the canvas";

  ot->invoke = WM_gesture_box_invoke;
  ot->exec = uidesign_select_box_exec;
  ot->modal = WM_gesture_box_modal;
  ot->cancel = WM_gesture_box_cancel;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;

  WM_operator_properties_gesture_box(ot);
  WM_operator_properties_select_operation_simple(ot);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Translate (Grab)
 * \{ */

struct UIDesignTranslateData {
  /** Per-node initial position recorded at invoke time. */
  Vector<UIDesignNode *> nodes;
  Vector<float2> initial_positions;
  /** Cursor anchor in canvas coordinates. */
  float anchor[2];
  ARegion *region;
};

static wmOperatorStatus uidesign_translate_invoke(bContext *C,
                                                  wmOperator *op,
                                                  const wmEvent *event)
{
  SpaceUIDesign *suid = space_uidesign(C);
  ARegion *region = CTX_wm_region(C);
  if (!suid || !region) {
    return OPERATOR_CANCELLED;
  }

  UIDesignTranslateData *data = MEM_new<UIDesignTranslateData>(__func__);
  data->region = region;
  region_to_canvas(region, event->mval, data->anchor);

  for (UIDesignNode &node : suid->nodes) {
    if (node.flag & UI_DESIGN_NODE_SELECTED) {
      data->nodes.append(&node);
      data->initial_positions.append(float2(node.position[0], node.position[1]));
    }
  }

  if (data->nodes.is_empty()) {
    MEM_delete(data);
    return OPERATOR_CANCELLED | OPERATOR_PASS_THROUGH;
  }

  op->customdata = data;
  WM_cursor_modal_set(CTX_wm_window(C), WM_CURSOR_NSEW_SCROLL);
  WM_event_add_modal_handler(C, op);
  return OPERATOR_RUNNING_MODAL;
}

static void uidesign_translate_exit(bContext *C, wmOperator *op)
{
  UIDesignTranslateData *data = static_cast<UIDesignTranslateData *>(op->customdata);
  if (data) {
    MEM_delete(data);
    op->customdata = nullptr;
  }
  WM_cursor_modal_restore(CTX_wm_window(C));
}

static void uidesign_translate_apply(UIDesignTranslateData *data, const float current[2])
{
  const float dx = current[0] - data->anchor[0];
  const float dy = current[1] - data->anchor[1];
  for (int i = 0; i < data->nodes.size(); i++) {
    data->nodes[i]->position[0] = data->initial_positions[i][0] + dx;
    data->nodes[i]->position[1] = data->initial_positions[i][1] + dy;
  }
}

static wmOperatorStatus uidesign_translate_modal(bContext *C,
                                                 wmOperator *op,
                                                 const wmEvent *event)
{
  UIDesignTranslateData *data = static_cast<UIDesignTranslateData *>(op->customdata);
  if (!data) {
    return OPERATOR_CANCELLED;
  }

  switch (event->type) {
    case MOUSEMOVE: {
      float current[2];
      region_to_canvas(data->region, event->mval, current);
      uidesign_translate_apply(data, current);
      ED_region_tag_redraw(data->region);
      return OPERATOR_RUNNING_MODAL;
    }
    case LEFTMOUSE:
    case EVT_RETKEY:
    case EVT_PADENTER:
      if (event->val == KM_RELEASE || event->type != LEFTMOUSE) {
        uidesign_translate_exit(C, op);
        notify_changed(C);
        return OPERATOR_FINISHED;
      }
      break;
    case EVT_ESCKEY:
    case RIGHTMOUSE: {
      /* Restore initial positions. */
      for (int i = 0; i < data->nodes.size(); i++) {
        data->nodes[i]->position[0] = data->initial_positions[i][0];
        data->nodes[i]->position[1] = data->initial_positions[i][1];
      }
      ED_region_tag_redraw(data->region);
      uidesign_translate_exit(C, op);
      return OPERATOR_CANCELLED;
    }
    default:
      break;
  }
  return OPERATOR_RUNNING_MODAL;
}

static void uidesign_translate_cancel(bContext *C, wmOperator *op)
{
  uidesign_translate_exit(C, op);
}

void UIDESIGN_OT_translate(wmOperatorType *ot)
{
  ot->name = "Move";
  ot->idname = "UIDESIGN_OT_translate";
  ot->description = "Move selected nodes on the canvas";

  ot->invoke = uidesign_translate_invoke;
  ot->modal = uidesign_translate_modal;
  ot->cancel = uidesign_translate_cancel;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO | OPTYPE_BLOCKING;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Delete
 * \{ */

static wmOperatorStatus uidesign_delete_exec(bContext *C, wmOperator * /*op*/)
{
  SpaceUIDesign *suid = space_uidesign(C);
  if (!suid) {
    return OPERATOR_CANCELLED;
  }

  bool any_removed = false;
  UIDesignNode *node = static_cast<UIDesignNode *>(suid->nodes.first);
  while (node) {
    UIDesignNode *next = node->next;
    if (node->flag & UI_DESIGN_NODE_SELECTED) {
      BLI_remlink(&suid->nodes, node);
      ed::uidesign::node_free(node);
      any_removed = true;
    }
    node = next;
  }

  if (!any_removed) {
    return OPERATOR_CANCELLED;
  }

  notify_changed(C);
  return OPERATOR_FINISHED;
}

void UIDESIGN_OT_delete(wmOperatorType *ot)
{
  ot->name = "Delete";
  ot->idname = "UIDESIGN_OT_delete";
  ot->description = "Delete the selected nodes";

  ot->exec = uidesign_delete_exec;
  ot->poll = uidesign_poll;

  ot->flag = OPTYPE_REGISTER | OPTYPE_UNDO;
}

/** \} */

}  // namespace blender
