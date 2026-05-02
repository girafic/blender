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

/* `uidesign_ops.cc` */
void operatortypes_register();
void keymap_register(wmKeyConfig *keyconf);

/* Default canvas content for new spaces. */
void document_init_default(SpaceUIDesign *suid);
void document_free(SpaceUIDesign *suid);
SpaceUIDesign *document_duplicate(const SpaceUIDesign *src);

/** Recursively free a node's children and type-specific payload. */
void node_free(UIDesignNode *node);

}  // namespace ed::uidesign

}  // namespace blender
