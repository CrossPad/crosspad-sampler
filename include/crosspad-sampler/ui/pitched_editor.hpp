// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifdef USE_LVGL

#include <lvgl.h>
#include "crosspad-gui/components/file_explorer.h"

namespace crosspad_sampler {

/// Create the editor overlay for a `KitEngine::Pitched` kit inside @p parent.
///
/// The pitched counterpart of pad_editor_create(): a pitched kit has no
/// per-pad sample to trim, so what it edits is the pad's note/volume/pan on
/// one tab and the instrument's zones and envelope on the other. Edits apply
/// to the bank that is playing; nothing reaches the card until Save.
///
/// @return the overlay's root object, or nullptr when the current kit is not
///         a pitched one.
lv_obj_t* pitched_editor_create(lv_obj_t* parent);

/// Tear the editor down. Safe when nothing is open.
void pitched_editor_destroy();
bool pitched_editor_is_open();

/// The editor as a part of the panel's place (crosspad-gui twin/place.h).
struct PitchedEditorPlace {
    explicit PitchedEditorPlace(crosspad_gui::Place& p);
    void show(crosspad_gui::Place& p) const;

    int tab, zone, step;
    crosspad_gui::FileExplorerPlace files;
};

} // namespace crosspad_sampler

#endif // USE_LVGL
