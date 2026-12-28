// SPDX-License-Identifier: GPL-3.0-or-later
/// The pad editor's info line and its file button: what they say.
///
/// The info line is one line under the picture that ends a text it has no
/// room for in dots, so a sentence that is too long loses its last words --
/// the ones that say what to press. The file button is 44 px wide and does
/// the same to a file name. Every sentence the line can show is listed here,
/// and tests/test_pad_editor_info.cpp measures each of them in the line's
/// font: a new one that does not fit fails `ctest` instead of reaching a
/// board.
///
/// A file name can be any length, so a line that carries one puts it through
/// with_name(), which shortens the name in its middle until the words after
/// it are back on the line.
#pragma once

#include "lvgl.h"

#include <cstdint>
#include <string>

namespace pad_editor_info {

/// The info line: the 320 px screen less the editor's 5 px padding on each side.
constexpr int32_t kWidth = 310;
/// The file button: what the top row leaves after back 30, PAD 50, REC MODE
/// 64, REV 34, the mode 42, COPY 28 and six 3 px gaps.
constexpr int32_t kFileButton = 44;

inline const lv_font_t* font() { return &lv_font_montserrat_10; }

/// The width of @p text on one line, in px.
/// (lv_text_get_size: public with this signature on LVGL 9.3 and 9.4+.)
inline int32_t width_of(const char* text)
{
    lv_point_t one;
    lv_text_get_size(&one, text, font(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return one.x;
}

/// True when @p text stays on one line of @p width px. It is the label's own
/// test: LV_LABEL_LONG_DOT puts the dots in a text that would wrap.
inline bool fits(const char* text, int32_t width = kWidth)
{
    lv_point_t one, wrapped;
    lv_text_get_size(&one, text, font(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_text_get_size(&wrapped, text, font(), 0, 0, width, LV_TEXT_FLAG_NONE);
    return wrapped.y <= one.y;
}

/// Where a line's file name goes: with_name() puts it in place of this.
constexpr char kNameMark[] = "{}";

/// @p line with @p name in place of its "{}". A name the line has no room for
/// keeps its start and its end with ".." between ("kick_808_l..rm.wav"), so
/// what follows it is still read. A line with no "{}" comes back as it is.
inline std::string with_name(const std::string& line, const std::string& name, int32_t width = kWidth)
{
    const size_t at = line.find(kNameMark);
    if (at == std::string::npos) return line;
    const std::string before = line.substr(0, at);
    const std::string after = line.substr(at + sizeof(kNameMark) - 1);
    std::string out = before + name + after;
    if (fits(out.c_str(), width)) return out;
    /* One character less at a time; the end keeps a third of what is left
     * (at most 8: ".wav" and what a tool put before it). */
    constexpr size_t kLeast = 6;
    for (size_t keep = name.size() > 2 ? name.size() - 2 : 0; keep >= kLeast; --keep) {
        const size_t tail = keep / 3 < 8 ? keep / 3 : 8;
        out = before + name.substr(0, keep - tail) + ".." + name.substr(name.size() - tail) + after;
        if (fits(out.c_str(), width)) break;
    }
    return out;   // still too long with 6 characters of the name: the label's dots do the rest
}

// ── the sentences ──────────────────────────────────────────────────────────
// X(name, text): said as it is.
#define PAD_EDITOR_INFO_FIXED(X)                                                            \
    X(kHitAPad,         "Hit a pad to edit it.")                                            \
    X(kNormAlready,     "NORM: already at full level, nothing to bring up.")                \
    X(kInputBusy,       "The input is busy -- nothing to record from yet.")                 \
    X(kCannotRecord,    "Cannot record now -- is the card in?")                             \
    X(kTakeStopped,     "The take stopped by itself.")                                      \
    X(kNothingRecorded, "Nothing was recorded.")                                            \
    X(kTrimmed,         "Recorded, trimmed to the sound.")                                  \
    X(kNothingToTrim,   "Recorded; nothing to trim off it.")                                \
    /* said before the tools' own reason, whatever its length */                            \
    X(kNormFailed,      "NORM failed: ")

// F(name, format, the widest arguments it is given): numbers and labels go in
// with snprintf, then a "{}" takes the file name through with_name().
// The effect labels are crosspad::padFxLabel's (TAPE STOP the widest), the
// presets crosspad::drumPresetLabel's (CUSTOM the widest).
#define PAD_EDITOR_INFO_FORMATS(F)                                                          \
    F(kRecording,       "Recording onto PAD %d -- let the pad go and it stops.", 16)        \
    F(kCopy,            "COPY: hit the pad to copy PAD %d onto -- COPY again to stop.", 16) \
    F(kDelArmed,        "DEL again takes {} off PAD %d.", 16)                               \
    F(kEffect,          "PAD %d: %s effect -- a sample or SYNTH replaces it.", 16, "TAPE STOP") \
    F(kSynth,           "PAD %d: drum synth %s -- the file button edits it.", 16, "CUSTOM") \
    F(kEmpty,           "PAD %d is empty -- the file button picks a sample, or SYNTH.", 16) \
    F(kReading,         "{}  reading ...")                                                  \
    F(kSample,          "{}  %.2f s | plays %.3f %s %.3f s (%.3f s)", 123.45, 123.456, "back to", 123.456, 123.456) \
    F(kNormDone,        "NORM: brought up to -0.3 dB as {}")

#define PAD_EDITOR_INFO_DECLARE(name, text, ...) inline constexpr char name[] = text;
PAD_EDITOR_INFO_FIXED(PAD_EDITOR_INFO_DECLARE)
PAD_EDITOR_INFO_FORMATS(PAD_EDITOR_INFO_DECLARE)
#undef PAD_EDITOR_INFO_DECLARE

// ── the file button ────────────────────────────────────────────────────────

/// On a pad with no sample.
inline constexpr char kButtonPick[] = LV_SYMBOL_DIRECTORY " pick";
/// On a synth pad: it opens the synth's window. The preset is on the picture
/// and on the info line; CUSTOM alone is a pixel wider than the button.
inline constexpr char kButtonSynth[] = LV_SYMBOL_SETTINGS " EDIT";

/// The file button's text for the sample @p file (its name, no folder): the
/// note and the name without its extension ("16.wav" is "16"), and of a name
/// still wider than the button its start with ".." after ("808_k..").
inline std::string button_name(const std::string& file, int32_t width = kFileButton)
{
    const std::string note = LV_SYMBOL_AUDIO " ";
    const size_t dot = file.find_last_of('.');
    const std::string stem = dot == std::string::npos || dot == 0 ? file : file.substr(0, dot);
    std::string out = note + stem;
    if (width_of(out.c_str()) <= width) return out;
    for (size_t keep = stem.size(); keep-- > 1;) {
        if ((static_cast<unsigned char>(stem[keep]) & 0xC0) == 0x80) continue;   // not inside a UTF-8 character
        out = note + stem.substr(0, keep) + "..";
        if (width_of(out.c_str()) <= width) break;
    }
    return out;
}

}  // namespace pad_editor_info
