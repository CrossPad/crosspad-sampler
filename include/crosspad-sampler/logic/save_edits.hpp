// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitInfo.hpp>

namespace crosspad_sampler {

/// Nothing in @p kit is an unsaved edit any more: it was written, or given up.
inline void clear_edit_marks(crosspad::KitInfo& kit)
{
    kit.instrument.dirty = false;
    for (auto& pad : kit.pads) {
        pad.dirty = false;
        pad.dirtyModified = false;
    }
}

/// @p kit with its edits to the card. False when the card did not take it: the
/// edits stay marked, so leaving asks again and the pads are kept in memory --
/// a kit with no marks drops them when another one is loaded.
inline bool save_kit_edits(crosspad::IKitManager& mgr, crosspad::KitInfo& kit)
{
    if (!mgr.saveKit(kit)) return false;
    clear_edit_marks(kit);
    return true;
}

} // namespace crosspad_sampler
