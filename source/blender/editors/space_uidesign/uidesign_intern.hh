/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spuidesign
 *
 * Internal declarations for the 2D UI/UX design editor.
 */

#pragma once

namespace blender {

struct ARegion;
struct bContext;
struct SpaceUIDesign;
struct UIDesignNode;
struct wmOperatorType;

namespace ed::uidesign {

/** Lazy runtime data for the editor (never written to .blend). */
struct SpaceUIDesign_Runtime {
  /** Whether the layout/draw cache has to be rebuilt before next draw. */
  bool needs_redraw = true;
};

/* `space_uidesign.cc` */
void main_region_draw(const bContext *C, ARegion *region);

/* Default canvas content for new spaces. */
void document_init_default(SpaceUIDesign *suid);
void document_free(SpaceUIDesign *suid);
SpaceUIDesign *document_duplicate(const SpaceUIDesign *src);

/** Recursively free a node's children and type-specific payload. */
void node_free(UIDesignNode *node);

/** Walk all top-level nodes (for now ignores children/groups for hit-tests). */
void deselect_all(SpaceUIDesign *suid);
/** Topmost (last in list) node containing the canvas-space point, or null. */
UIDesignNode *node_at_point(SpaceUIDesign *suid, const float pt[2]);

}  // namespace ed::uidesign

}  // namespace blender

/* -------------------------------------------------------------------- *
 * Operators - declared in C++ namespace `blender` so they match Blender's
 * convention for `wmOperatorType` callbacks (`OPNAME_OT_action`).
 * -------------------------------------------------------------------- */

namespace blender {

/* `uidesign_ops.cc` */
void UIDESIGN_OT_rectangle_add(wmOperatorType *ot);
void UIDESIGN_OT_ellipse_add(wmOperatorType *ot);
void UIDESIGN_OT_frame_add(wmOperatorType *ot);
void UIDESIGN_OT_delete(wmOperatorType *ot);
void UIDESIGN_OT_select(wmOperatorType *ot);
void UIDESIGN_OT_select_all(wmOperatorType *ot);
void UIDESIGN_OT_select_box(wmOperatorType *ot);
void UIDESIGN_OT_translate(wmOperatorType *ot);

}  // namespace blender
