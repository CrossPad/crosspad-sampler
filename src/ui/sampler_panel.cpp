// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef USE_LVGL


#include <lvgl.h>
#include "crosspad-gui/design/cp_scale.h"
#include "crosspad-gui/components/nav_group.h"
#include "crosspad-sampler/SamplerPlatformCallbacks.hpp"
#include "crosspad-sampler/SamplerConfig.hpp"
#include "crosspad-sampler/ui/sampler_panel.hpp"
#include "crosspad-sampler/ui/waveform_view.hpp"
#include "crosspad-sampler/ui/pad_editor.hpp"
#include "crosspad-sampler/ui/pitched_editor.hpp"
#include "crosspad-sampler/waveform/waveform_cache.hpp"
#include "crosspad-sampler/logic/kit_load_task.hpp"
#include "crosspad-sampler/ui/kit_convert_dialog.hpp"
#include "crosspad-sampler/waveform/waveform_loader.hpp"

// crosspad-gui
#include "crosspad-gui/crosspad_gui.h"   // styles, widgets, App class
#include "crosspad-gui/components/app_orchestrator.h"
#include "crosspad-gui/components/scope_view.h"
#include "crosspad-gui/components/segment_meter.h"
#include "crosspad-gui/CrosspadGuiVersion.hpp"
#include "crosspad-gui/components/ui_modal.h"
#include "crosspad-gui/widgets/gui_helpers.h"

// crosspad-core
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/pad/PadLedController.hpp>
#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/sampletools/SliceMath.hpp>
#include "crosspad-sampler/PreviewPlayer.hpp"
#include <string>
#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/event/IEventBus.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/platform/IClock.hpp>
#include <crosspad/settings/CrosspadSettings.hpp>
#include <crosspad/status/CrosspadStatus.hpp>
#include <crosspad/led/RgbColor.hpp>
#include <crosspad/led/HtmlColor.hpp>
#include <crosspad/instrument/PitchedInstrument.hpp>

#include <string>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <atomic>
#include <vector>
#include <memory>

using crosspad::IPadLogicHandler;
using crosspad::PadManager;
using crosspad::RgbColor;
using crosspad::HtmlColor;
#if CROSSPAD_GUI_VERSION_MAJOR >= 2   // gui 1.x has these in the global namespace
using crosspad_gui::create_segment_meter;
#endif

namespace crosspad_sampler {

// ── Portable millis() replacement ───────────────────────────────────────
static uint32_t portable_millis() {
    auto* clk = crosspad::getPlatformServices().clock;
    if (clk) return static_cast<uint32_t>(clk->getTimeUs() / 1000);
    return lv_tick_get();
}

lv_subject_t s_pad_sampler; // subject for the last pressed pad (non-static: shared with pad_editor)
static lv_subject_t s_kit_name; // subject for the kit name label
static lv_subject_t s_audio_idx; // subject for the audio index
static lv_subject_t s_audio_name; // subject for the audio name label
static lv_subject_t s_audio_time; // subject for the audio time label
static lv_subject_t s_pWaveform; // subject for the waveform display pointer

static lv_obj_t * buttonFrame = NULL; // frame for the sampler buttons
static lv_obj_t * pickKitBtn = NULL; // pick kit button
static lv_obj_t * kitPitchBtn = NULL; // TR: the whole kit's transpose, turned
static lv_obj_t * previewBtn = NULL;   // plays the kit's preview.mid, looping
static lv_obj_t * previewLabel = NULL;
static lv_timer_t * previewTimer = NULL;

/* The device's colours, as the Recorder and the pad editor wear them: flat
 * dark buttons with light text, the accent (and dark text) on what is on,
 * a white outline on what the encoder is at. */
static const lv_color_t kBg     = lv_color_hex(0x16181B);
static const lv_color_t kPanel  = lv_color_hex(0x20242A);
static const lv_color_t kText   = lv_color_hex(0xE8EAED);
static const lv_color_t kDim    = lv_color_hex(0x7B828B);
static const lv_color_t kInk    = lv_color_hex(0x16181B);
static const lv_color_t kAccent = lv_color_hex(0xC6FF47);
static const lv_color_t kFocus  = lv_color_hex(0xFFFFFF);

static lv_obj_t * fullLevelBtn = NULL;   // Full level / 16 levels, along the bottom
static lv_obj_t * levelsBtn    = NULL;
static lv_obj_t * levelsLabel  = NULL;
static lv_obj_t * padChip      = NULL;   // "PAD 5" in the pad's colour, on the top row

static void style_button(lv_obj_t * b, int32_t w, int32_t h)
{
    lv_obj_set_size(b, CP_S(w), CP_S(h));
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_radius(b, CP_S(6), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, kPanel, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    /* On the button, not the label: the label takes it, so a lit switch reads
     * dark on the accent. */
    lv_obj_set_style_text_color(b, kText, 0);
    crosspad_gui::nav_focus_ring(b, kFocus);
}

static lv_obj_t * make_button(lv_obj_t * parent, int32_t w, const char * text, lv_event_cb_t cb, void * ud = nullptr)
{
    lv_obj_t * b = lv_button_create(parent);
    style_button(b, w, 22);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t * l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(l, LV_PCT(100), 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* ── TR: the whole kit up or down in semitones ─────────────────────────
 * KitInfo::pitch, the field a Slice kit's PITCH already is: every pad plays
 * its own pitch plus the kit's, a take builds it in (buildTakeSpec), and a
 * turn sets all sixteen in the engine at once -- one number a pad, the next
 * note picks it up, nothing is read or rendered. Kept with the kit in
 * memory, written to kit.json only when the kit is saved. A Pitch kit is
 * played by the pitched engine and transposes in Pitch Play, so TR hides. */
constexpr int kKitPitchMax = 12;

static crosspad::KitInfo * current_kit()
{
    return crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
}

static void kit_pitch_show()
{
    if (!kitPitchBtn) return;
    crosspad::KitInfo * kit = current_kit();
    if (!kit || !kit->playsOnSampler()) { lv_obj_add_flag(kitPitchBtn, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(kitPitchBtn, LV_OBJ_FLAG_HIDDEN);
    char buf[12];
    std::snprintf(buf, sizeof(buf), "TR %+d", (int)kit->pitch);
    lv_label_set_text(lv_obj_get_child(kitPitchBtn, 0), buf);
}

/// A click starts or ends turning; a detent while turning is a semitone.
static void kit_pitch_cb(lv_event_t * e)
{
    lv_obj_t * b = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
    lv_group_t * g = lv_obj_get_group(b);
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        if (g) {
            const bool editing = lv_group_get_editing(g) && lv_group_get_focused(g) == b;
            lv_group_focus_obj(b);
            lv_group_set_editing(g, !editing);
        }
        return;
    }
    const uint32_t key = lv_event_get_key(e);
    const int d = key == LV_KEY_RIGHT || key == LV_KEY_UP ? 1 : key == LV_KEY_LEFT || key == LV_KEY_DOWN ? -1 : 0;
    crosspad::KitInfo * kit = current_kit();
    if (!d || !kit || !kit->playsOnSampler()) return;
    const int next = std::max(-kKitPitchMax, std::min(kKitPitchMax, kit->pitch + d));
    if (next == kit->pitch) return;
    kit->pitch = (int8_t)next;
    auto & cbs = sampler_get_platform_callbacks();
    if (cbs.player.setPadPitch) {
        for (uint8_t n = 0; n < KIT_PADS; ++n) cbs.player.setPadPitch(n, kit->pads[n].pitch + kit->pitch);
    }
    kit_pitch_show();
}

static lv_obj_t * make_row(lv_obj_t * parent, int32_t h)
{
    lv_obj_t * r = lv_obj_create(parent);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, LV_PCT(100), CP_S(h));
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, CP_S(3), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    /* The encoder's outline sits outside its button: clipped by the row, only
     * the edge facing the next button showed. */
    lv_obj_add_flag(r, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    return r;
}

static void set_lit(lv_obj_t * b, bool on)
{
    if (!b) return;
    lv_obj_set_style_bg_color(b, on ? kAccent : kPanel, 0);
    lv_obj_set_style_text_color(b, on ? kInk : kText, 0);
}

/* The two performance switches read their state from the pad logic, so a
 * mode changed from anywhere else (a kit reload, a later CDC verb) shows
 * up here too. "16 levels" says which levels and names the source pad while
 * it is on. */
static void perf_modes_sync()
{
    using Levels = crosspad_sampler::SamplerPadLogic::Levels;
    auto& logic = getSamplerPadLogic();
    set_lit(fullLevelBtn, logic.fullLevel());
    set_lit(levelsBtn, logic.sixteenLevels());
    if (levelsLabel) {
        const unsigned pad = (unsigned)logic.sixteenLevelsSource() + 1;
        switch (logic.levels()) {
            case Levels::Velocity: lv_label_set_text_fmt(levelsLabel, "16 LEVELS: PAD %u", pad); break;
            case Levels::Pitch:    lv_label_set_text_fmt(levelsLabel, "16 PITCH: PAD %u", pad); break;
            default:               lv_label_set_text(levelsLabel, "16 LEVELS"); break;
        }
    }
}

/// The button is the transport, so its face is the only state the user sees.
static void preview_sync_label()
{
    if (!previewLabel) return;
    lv_label_set_text(previewLabel,
        crosspad_sampler::previewPlayer().running() ? LV_SYMBOL_STOP : LV_SYMBOL_PLAY);
}
static lv_obj_t * waveformCanvas = NULL; // waveform display canvas
/* The provider found nothing in the cache for the pad on screen and asked the
 * loader for it; the pad timer redraws once it lands instead of leaving the
 * box empty until the next pad change. */
static bool waveformPending = false;
static lv_obj_t * waveformPlayhead = NULL; // overlay line showing playback position
static lv_obj_t * waveformStartMarker = NULL; // green marker for start position
static lv_obj_t * waveformEndMarker = NULL; // red marker for end position
static lv_obj_t * scopeView = NULL;
static lv_obj_t * vuMeter = NULL;
static lv_obj_t * waveformModeLabel = NULL;

enum class WaveformDisplayMode : uint8_t { File, Live, HistoryRms, Spectrum };
static WaveformDisplayMode waveformDisplayMode = WaveformDisplayMode::File;
/* -2 until first sync, -1 without a source, 0 for the 16-pad sampler and 1
 * for the pitched engine. A source change also resets the RMS history. */
static int scopeSourceKind = -2;

/// Set from the pad thread, consumed on the LVGL thread (the pad editor's
/// timer, and the panel's own poll). Nothing but an integer crosses over.
std::atomic<int> g_padPressPending{0};

/// Which pads are down right now, one bit each: set on press, cleared on
/// release, read on the LVGL thread. REC MODE's take runs for exactly as long
/// as its pad is held, and the state is this mask rather than the two events --
/// a press and a release that both land between two of the editor's ticks
/// cancel each other out instead of leaving a take running with nothing
/// holding it.
std::atomic<uint32_t> g_padHeldMask{0};

/// REC MODE is on in the pad editor. The pad is the recorder's trigger there,
/// so a hit must not also sound: it would be in the take, and with the Pads
/// input it would be the take.
std::atomic<bool> g_padEditorRecArm{false};

class PadEditorLogicHandler : public IPadLogicHandler {
public:

    void onActivate(PadManager& padManager) override {
        LV_LOG_INFO("Pad editor logic activated");
    }
    void onDeactivate(PadManager& padManager) override {
        LV_LOG_INFO("Pad editor logic deactivated");
    }
    /// A finger, or the sequencer playing a pattern back. Only a finger is
    /// navigation: a scene running under an open editor moved the editor onto
    /// whatever the pattern hit next, so the pad being worked on was lost on
    /// every step -- and in REC MODE the take would have landed on it. The
    /// sound is not gated, only who gets to steer the UI.
    static bool played_by_hand(PadManager& padManager, uint8_t padIdx) {
        const crosspad::EventSource src = padManager.pressSource(padIdx);
        return src != crosspad::EventSource::SequencerCallback &&
               src != crosspad::EventSource::SequencerInput;
    }

    void onPadPress(PadManager& padManager, uint8_t padIdx, uint8_t velocity) override {
        const bool byHand = played_by_hand(padManager, padIdx);
        if (padIdx < 32 && byHand) g_padHeldMask.fetch_or(1u << padIdx, std::memory_order_relaxed);
        crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (kit == NULL) return;

        /* The pad you hit is the pad you are editing -- but not from here.
         * This runs on whatever thread delivers pad events (the STM32 UART task
         * on this hardware), and the subject's observers are LVGL widgets:
         * setting it directly walked LVGL's invalidation list from two threads
         * at once. That is a task watchdog on the UART task with lv_inv_area in
         * its backtrace, and a UI that never comes back. The editor's own timer
         * picks this up on the LVGL thread. */
        if (byHand) g_padPressPending.store(padIdx + 1, std::memory_order_relaxed);

        /* REC MODE: the hit is the record button being pressed, and nothing
         * else. The pad's own sample would be recorded along with whatever the
         * pad was struck for. */
        if (g_padEditorRecArm.load(std::memory_order_relaxed)) return;

        crosspad::Pad * pad = &kit->pads[padIdx];
        if (pad->sampleCount == 0 && !pad->synth) return;

        // The same path SamplerPadLogic::onPadPress takes; the engine's own
        // per-pad loop config decides one-shot vs loop, not the caller.
        crosspad::getEventBus().postSamplePlayback(
            padIdx, /*wavIdx=*/0, /*isOn=*/true, crosspad::EventSource::App, velocity);
    }

    void onPadRelease(PadManager& padManager, uint8_t padIdx) override {
        /* The same hand that set the bit clears it: a pattern step landing on
         * a pad a finger is holding would otherwise close the take under it. */
        if (padIdx < 32 && played_by_hand(padManager, padIdx))
            g_padHeldMask.fetch_and(~(1u << padIdx), std::memory_order_relaxed);
        crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (!kit) return;
        if (g_padEditorRecArm.load(std::memory_order_relaxed)) return;   // nothing sounded

        // Hold mode: cut playback on release, same as the main sampler window.
        if (kit->parsed && kit->pads[padIdx].playbackMode == 1) {
            crosspad::getEventBus().postSamplePlayback(
                padIdx, /*wavIdx=*/0, /*isOn=*/false, crosspad::EventSource::App);
        }
    }
    void onPadPressure(PadManager& padManager, uint8_t padIdx, uint8_t pressure) override {}
};

static std::shared_ptr<PadEditorLogicHandler> g_samplerPadEditorLogic; // shared pointer to the pad editor logic handler

static lv_obj_t * g_parentContainer = NULL; // parent container for overlays
static bool g_prevNoteOffOnRelease = false; // store previous global setting to restore after destroy

// Button child index (row-major from top-left) -> displayed label number (1-16).
// Physical pad p lives on child notes[p]-1, whose label is p+1 — so the label
// is the pad number, and the button for pad p is child notes[p]-1.
static const int notes[] = {13, 14, 15, 16, 9, 10, 11, 12, 5, 6, 7, 8, 1, 2, 3, 4};
#define NOTES_MAX_QUEUE_LEN 100

/// What the name and the wave show; none again with every new screen.
static uint8_t lastDisplayedPad = 0;
static uint8_t lastDisplayedSampleIdx = 255;
static int s_selectedPad = -1;   // outlined on the grid, 0-based; -1 none

/// What each pad's button shows, so the poll repaints a pad when its colour
/// changes as well as when it starts or stops sounding.
struct PaintedPad { RgbColor color; bool active = false; };
static PaintedPad s_painted[16];

/* From this many pads repainted at once the grid is redrawn as one area: each
 * area costs LVGL 1-2 ms before its first pixel, and past 32 in a frame
 * (LV_INV_BUF_SIZE) it redraws the whole screen, which a kit change under the
 * fingers reached. Asked for before the pads' own, which then add none. */
constexpr int kPadsRedrawnAsOne = 6;

/// A pad on the grid in its kit colour: faint at rest, full with dark ink
/// while it sounds.
static void paint_pad(int pad, RgbColor c, bool active)
{
    if (!buttonFrame || pad < 0 || pad >= 16) return;
    lv_obj_t * btn = lv_obj_get_child(buttonFrame, notes[pad] - 1);
    if (!btn) return;
    lv_obj_set_style_bg_color(btn, lv_color_make(c.R, c.G, c.B), 0);
    lv_obj_set_style_bg_opa(btn, active ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_style_text_color(btn, active ? kInk : kText, 0);
    s_painted[pad] = {c, active};
}

/// The last pad hit: outlined on the grid, named on the top row in its colour.
static void show_selected_pad(int pad)
{
    if (buttonFrame) {
        if (s_selectedPad >= 0 && s_selectedPad < 16) {
            lv_obj_set_style_outline_width(lv_obj_get_child(buttonFrame, notes[s_selectedPad] - 1), 0, 0);
        }
        if (pad >= 0 && pad < 16) {
            lv_obj_t * btn = lv_obj_get_child(buttonFrame, notes[pad] - 1);
            lv_obj_set_style_outline_color(btn, kFocus, 0);
            lv_obj_set_style_outline_width(btn, CP_S(2), 0);
            lv_obj_set_style_outline_pad(btn, CP_S(1), 0);
        }
    }
    s_selectedPad = pad;
    if (!padChip) return;
    lv_obj_t * l = lv_obj_get_child(padChip, 0);
    if (pad < 0 || pad >= 16) {
        lv_label_set_text(l, "PAD -");
        lv_obj_set_style_text_color(padChip, kDim, 0);
        return;
    }
    lv_label_set_text_fmt(l, "PAD %d", pad + 1);
    const RgbColor c = crosspad::getPadManager().getPadColor((uint8_t)pad);
    lv_obj_set_style_text_color(padChip, lv_color_make(c.R, c.G, c.B), 0);
}


static lv_timer_t * timerPad = NULL;
static lv_group_t * g_sampler = NULL; // group for the sampler buttons

static void (*s_on_back)() = nullptr; // back button callback (calls app->destroyApp())

// One callback for press, release and click, switched on the playback mode.
/* The gate the on-screen pads hold a note for. They sound on the click, not on
 * the touch-down, so there is no finger still on the pad to end the note — a
 * length has to be chosen, and this is long enough to hear a sample start and
 * short enough not to stack up under fast tapping. */
static constexpr uint32_t kScreenPadGateMs = 150;

static void screen_pad_gate_cb(lv_timer_t * t) {
    const int padIdx = (int)(intptr_t)lv_timer_get_user_data(t);
    crosspad::getPadManager().handlePadRelease(padIdx);
    lv_timer_delete(t);
}

/* Click, not press. A press-triggered pad made every screen-wide swipe that
 * crossed the pad row fire a note before it could become a swipe, which is
 * what made gestures on this panel awkward to land. LVGL sends CLICKED only
 * when the press was not lost, and the gesture layer cancels the press with
 * lv_indev_wait_release() — so a drag across the pads is silent, and a tap
 * still plays. The 16 physical pads are untouched by any of this. */
static void Sampler_pad_event_cb(lv_event_t * e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t * obj = (lv_obj_t * )lv_event_get_target(e);
    if (!obj) return;
    lv_obj_t * label = lv_obj_get_child(obj, 0);
    if (!label) return;
    int displayIdx = atoi(lv_label_get_text(label)); // shown label number
    if (displayIdx < 1 || displayIdx > 16) return;
    int padIdx = displayIdx - 1;

    lv_subject_set_int(&s_pad_sampler, padIdx + 1);

    if (code != LV_EVENT_CLICKED) return;

    crosspad::getPadManager().handlePadPress(padIdx, 100);
    lv_timer_t * gate = lv_timer_create(screen_pad_gate_cb, kScreenPadGateMs,
                                        (void*)(intptr_t)padIdx);
    lv_timer_set_repeat_count(gate, 1);
}



static uint8_t lastPadPressed = 255; // Track last pad for timing
static long startPlayTime = 0; // start time of the sample playback
static uint8_t padIdxTime = 0; // pad index for the time display
static float lastPlayheadProgress = 0.0f; // Track playhead to detect restart

static volatile bool appIsDestroying = false; // Flag to indicate app destruction
static volatile bool samplerAppActive = false; // Track if sampler app is active


static uint8_t currentSampleIndex[16] = {0};
static lv_obj_t * padModeIndicators[16] = {nullptr};
static uint8_t lastPlaybackMode[16];
/* The source mark, top right of a pad: "~" while it plays the drum synth,
 * nothing for a sample (the usual case). */
static lv_obj_t * padSourceIndicators[16] = {nullptr};
static int8_t lastPadSynth[16];
static bool padModeIndicatorsInitialized = false;

static SampleInfo currentSampleInfo = {};
static bool sampleInfoValid = false;
static char infoPath[128] = {0};

/* The waveform cache's entry for a pad's sample, which also says the file's
 * length and rate -- found without asking the card. Resolving the sample's
 * path (crosspad::resolveKitSamplePath(): a stat() per layout) ran here on
 * every hit and at every refresh while a pad sounded. Each stat takes the SD
 * volume's lock, audio_bg waits for it, the LVGL thread inherits audio_bg's
 * priority -- and keeps it to the end of its frame, since it holds its own
 * lock too: the pad path on core 0 stalled 25-47 ms behind a render at
 * priority 18 (SMPL_STALL, a 1 ms sampler of core 0). A miss is the loader's
 * to resolve (waveform_loader_request_pad()). */
static WaveformCacheEntry* pad_wave(const crosspad::KitInfo& kit, uint8_t pad, uint8_t slot) {
    if (pad >= KIT_PADS || slot >= kit.pads[pad].samples.size()) return nullptr;
    return waveform_cache_find_kit_sample(kit.path.c_str(), kit.pads[pad].samples[slot].sample.c_str());
}

// ── Engine callbacks, from the audio engine's NoteOn/NoteOff ───────────────
// GUI state only; the PadManager and EventBus side is platform-side, in
// SamplerPlatformCallbacks.cpp.

void sampler_on_engine_note_on(uint8_t note, uint8_t wavIdx)
{
    LV_LOG_INFO("SSP on cb: %u-%u", note, wavIdx);
    if (note < 16) {
        currentSampleIndex[note] = wavIdx;

        // Reset on every note-on, so the timing is per hit.
        padIdxTime = note;
        startPlayTime = portable_millis();
        lastPlayheadProgress = 0.0f;

        sampleInfoValid = false;
        infoPath[0] = '\0';

        LV_LOG_INFO("Timer reset: pad=%u, wavIdx=%u, time=%lu", note, wavIdx, (unsigned long)startPlayTime);
    }
}

void sampler_on_engine_note_off(uint8_t note, uint8_t wavIdx)
{
    LV_LOG_INFO("SSP off cb: %u-%u", note, wavIdx);
    (void)note;
    (void)wavIdx;
}

static lv_obj_t * g_saveConfirmDialog = NULL;   // the "Unsaved changes" dialog while it is open

static bool HasDirtyPads(std::vector<uint8_t>& dirtyPadNumbers) {
    dirtyPadNumbers.clear();
    crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
    if (kit == NULL) return false;

    for (uint8_t i = 0; i < KIT_PADS; i++) {
        if (kit->pads[i].dirtyModified) {
            dirtyPadNumbers.push_back(i + 1); // Store 1-based pad numbers for display
        }
    }
    // A pitched kit's edits are the instrument's, not any pad's; without this
    // the leave-app prompt never appeared for them.
    return !dirtyPadNumbers.empty() || kit->instrument.dirty;
}

static std::string FormatDirtyPadsList(const std::vector<uint8_t>& dirtyPadNumbers) {
    std::string result = "Modified pads: ";
    for (size_t i = 0; i < dirtyPadNumbers.size(); i++) {
        result += std::to_string(dirtyPadNumbers[i]);
        if (i < dirtyPadNumbers.size() - 1) {
            result += ", ";
        }
    }
    return result;
}

// Deferred, so LVGL objects are not destroyed during event processing.
static void close_sampler_async(void*) {
    if (s_on_back) {
        s_on_back();
    } else {
        auto& orch = crosspad_gui::AppOrchestrator::getInstance();
        auto* running = orch.getRunningApp();
        if (running && running->isStarted()) {
            running->destroyApp();
            orch.setRunningApp(nullptr);
        }
    }
}

/* Save, Discard or Cancel on leaving with edits. Index -1 is the power
 * button's back, or the panel going first; either stays like Cancel. */
static void save_choice_cb(int index, void *) {
    g_saveConfirmDialog = NULL;
    crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
    if (index == 0) {
        LV_LOG_INFO("Saving kit before closing...");
        auto* kitMgr = crosspad::getKitManager();
        if (kitMgr && kit) kitMgr->saveKit(*kit);
    } else if (index == 1) {
        LV_LOG_INFO("Discarding changes - reloading kit...");
    } else {
        LV_LOG_INFO("Cancel close operation");
        return;
    }
    if (kit != NULL) {
        kit->instrument.dirty = false;
        for (uint8_t i = 0; i < KIT_PADS; i++) {
            kit->pads[i].dirty = false;
            kit->pads[i].dirtyModified = false;
        }
        if (index == 1) kit_load_task_discard_edits();
    }
    lv_async_call(close_sampler_async, nullptr);
}

static void ShowSaveConfirmationDialog(lv_obj_t * panel) {
    std::vector<uint8_t> dirtyPadNumbers;
    if (!HasDirtyPads(dirtyPadNumbers)) {
        lv_async_call(close_sampler_async, nullptr);
        return;
    }
    if (g_saveConfirmDialog != NULL) return;   // already asking

    std::string message = "Save the changes to the kit before leaving?";
    if (!dirtyPadNumbers.empty()) message += "\n" + FormatDirtyPadsList(dirtyPadNumbers);
    static const ui_modal_button_t kButtons[] = {
        {"Save", UI_MODAL_BUTTON_PRIMARY},
        {"Discard", UI_MODAL_BUTTON_DANGER},
        {"Cancel", UI_MODAL_BUTTON_NORMAL},
    };
    g_saveConfirmDialog = ui_modal_choice("Unsaved changes", message.c_str(), kButtons, 3, 0,
                                          save_choice_cb, nullptr, nullptr);
}

/* Already inside namespace crosspad_sampler -- see the top of the file. */
bool sampler_panel_confirm_exit() {
    std::vector<uint8_t> dirty;
    if (!HasDirtyPads(dirty)) return false;
    ShowSaveConfirmationDialog(g_parentContainer);
    return true;
}

static void PickKit_button_cb(lv_event_t * e) {
    (void)e;
    const auto& cb = sampler_get_platform_callbacks().kitSelector;
    if (cb.openSelector) cb.openSelector();
}

static uint32_t scope_pull_engine(void* ctx, float* out, uint32_t n,
                                  float* hz, uint32_t* sampleRate) {
    auto* inst = static_cast<crosspad::PitchedInstrument*>(ctx);
    *hz         = inst->lastNoteHz();
    *sampleRate = inst->scopeTap().sampleRate();
    return inst->scopeTap().snapshot(out, n);
}

static uint32_t scope_pull_sampler(void*, float* out, uint32_t n,
                                   float* hz, uint32_t* sampleRate) {
    const auto& cb = sampler_get_platform_callbacks().player;
    if (!cb.getLiveScopeData) return 0;
    return cb.getLiveScopeData(out, n, hz, sampleRate);
}

static void set_live_scope_capture(bool enabled) {
    if (scopeSourceKind == 1) {
        auto* inst = crosspad::getPlatformServices().pitchedInstrument;
        if (!inst) return;
        auto& tap = inst->scopeTap();
        if (enabled && !tap.enabled()) {
            tap.clear();
            tap.setEnabled(true);
        } else if (!enabled) {
            tap.setEnabled(false);
        }
    } else if (scopeSourceKind == 0) {
        const auto fn = sampler_get_platform_callbacks().player.setLiveScopeEnabled;
        if (fn) fn(enabled);
    }
}

static void waveform_mode_click_cb(lv_event_t*);
static void sync_engine_view();

/// The scope's size in design px: the waveform canvas', or the whole panel's
/// where the waveform is drawn at the display's own pixels.
static int32_t scopeW = WAVEFORM_CANVAS_WIDTH;
static int32_t scopeH = WAVEFORM_CANVAS_HEIGHT;

/// (Re)create the scope view if it doesn't exist yet. create_scope_view()
/// needs a ~21 KB contiguous PSRAM block; a fragmented heap at panel-create
/// time (e.g. right after browsing 40 kits' thumbnails in the selector) can
/// fail it silently, and every guard below reads that as "no scope, ever" —
/// the waveform click then does nothing, permanently, for the rest of the
/// app's lifetime. Retrying on click costs nothing when it already exists,
/// and gives a click made after memory freed up elsewhere a real chance.
static void ensure_scope_view() {
    if (scopeView || !waveformCanvas) return;
    lv_obj_t* cont = lv_obj_get_parent(waveformCanvas);
    scopeView = create_scope_view(cont, scopeW, scopeH);
    if (!scopeView) return;
    lv_obj_center(scopeView);   // over the waveform, in its panel
    lv_obj_add_flag(scopeView, LV_OBJ_FLAG_HIDDEN);
    scope_view_set_active(scopeView, false);
    lv_obj_add_event_cb(scopeView, waveform_mode_click_cb, LV_EVENT_CLICKED, nullptr);
    crosspad_gui::nav_focus_ring(scopeView, kFocus);
    lv_obj_set_style_outline_pad(scopeView, 0, LV_STATE_FOCUS_KEY);   // it draws over its whole area
}

static void apply_waveform_display_mode() {
    if (!scopeView || !waveformCanvas) return;

    const bool showScope = waveformDisplayMode != WaveformDisplayMode::File
                        && scopeSourceKind >= 0;
    /* The encoder steps the modes on FILE, and on the scope that takes its
     * place: whichever is shown keeps the focus the other had. */
    lv_obj_t* focused = g_sampler ? lv_group_get_focused(g_sampler) : nullptr;
    const bool stepping = focused && (focused == waveformModeLabel || focused == scopeView);
    if (stepping && !lv_obj_get_group(scopeView)) lv_group_add_obj(g_sampler, scopeView);
    scope_view_set_active(scopeView, false);
    if (showScope) {
        scope_view_set_mode(scopeView,
            waveformDisplayMode == WaveformDisplayMode::Spectrum
                ? crosspad_gui::ScopeViewMode::Spectrum
                : waveformDisplayMode == WaveformDisplayMode::HistoryRms
                    ? crosspad_gui::ScopeViewMode::HistoryRms
                    : crosspad_gui::ScopeViewMode::Live);
        set_live_scope_capture(true);
        lv_obj_clear_flag(scopeView, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(waveformCanvas, LV_OBJ_FLAG_HIDDEN);
        scope_view_set_active(scopeView, true);
    } else {
        set_live_scope_capture(false);
        lv_obj_add_flag(scopeView, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(waveformCanvas, LV_OBJ_FLAG_HIDDEN);
    }

    if (waveformModeLabel) {
        if (showScope) {
            lv_obj_add_flag(waveformModeLabel, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text_static(waveformModeLabel, "FILE");
            lv_obj_clear_flag(waveformModeLabel, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (stepping) lv_group_focus_obj(showScope ? scopeView : waveformModeLabel);
}

static void waveform_mode_click_cb(lv_event_t*) {
    if (!scopeView) {
        ensure_scope_view();
        if (!scopeView) return;   // still no contiguous PSRAM for it
        sync_engine_view();       // never ran while scopeView was null
    }
    if (scopeSourceKind < 0) {
        waveformDisplayMode = WaveformDisplayMode::File;
    } else if (waveformDisplayMode == WaveformDisplayMode::File) {
        waveformDisplayMode = WaveformDisplayMode::Live;
    } else if (waveformDisplayMode == WaveformDisplayMode::Live) {
        waveformDisplayMode = WaveformDisplayMode::HistoryRms;
    } else if (waveformDisplayMode == WaveformDisplayMode::HistoryRms) {
        waveformDisplayMode = WaveformDisplayMode::Spectrum;
    } else {
        waveformDisplayMode = WaveformDisplayMode::File;
    }
    apply_waveform_display_mode();
}

/// Select the appropriate live source when the kit's engine changes. The
/// file/live/RMS choice itself is controlled by clicking the waveform.
static void sync_engine_view() {
    if (!scopeView || !waveformCanvas) return;

    auto* mgr  = crosspad::getKitManager();
    auto* kit  = mgr ? mgr->getCurrentKit() : nullptr;
    auto* inst = crosspad::getPlatformServices().pitchedInstrument;
    const bool pitched = kit && kit->engine == crosspad::KitEngine::Pitched && inst;
    const bool sampler = sampler_get_platform_callbacks().player.getLiveScopeData != nullptr;
    const int sourceKind = pitched ? 1 : (sampler ? 0 : -1);
    if (sourceKind == scopeSourceKind) return;
    scope_view_set_active(scopeView, false);
    set_live_scope_capture(false);
    scopeSourceKind = sourceKind;

    if (sourceKind == 1) {
        scope_view_set_source(scopeView, scope_pull_engine, inst);
        waveformDisplayMode = WaveformDisplayMode::Live;
    } else if (sourceKind == 0) {
        scope_view_set_source(scopeView, scope_pull_sampler, nullptr);
        waveformDisplayMode = WaveformDisplayMode::File;
    } else {
        scope_view_clear_source(scopeView);
        waveformDisplayMode = WaveformDisplayMode::File;
    }
    apply_waveform_display_mode();
}

// Timer-based pad state monitoring.

static void check_pad_timer_cb(lv_timer_t * timer) {
    // Skip everything while the app is being destroyed: the LVGL objects and
    // styles are already freed.
    if (appIsDestroying) return;

    sync_engine_view();
    kit_convert_dialog_tick(g_sampler);

    static long lastTime = 0;
    static char time_str[40]; // "M:SS:T / M:SS:T", sized for the widest ints snprintf can emit
    static crosspad::KitInfo * lastKit = NULL; // last kit

    int repainted = 0;
    for (uint8_t pad = 0; pad < 16; pad++) {
        bool currentlyPlaying = crosspad::getPadManager().isPadPlaying(pad);
        bool currentlyPressed = crosspad::getPadManager().isPadPressed(pad);
        bool currentlyActive = currentlyPlaying || currentlyPressed;

        // On every press, even a repeat, so the pad editor keeps up.
        if (currentlyPressed) {
            lv_subject_set_int(&s_pad_sampler, (pad + 1));
            lastPadPressed = pad;
            padIdxTime = pad;
        }

        const RgbColor shown = currentlyActive ? crosspad::getPadManager().getPressedColor(pad)
                                               : crosspad::getPadManager().getPadColor(pad);
        if (currentlyActive != s_painted[pad].active || !(shown == s_painted[pad].color)) {
            if (++repainted == kPadsRedrawnAsOne && buttonFrame) lv_obj_invalidate(buttonFrame);
            paint_pad(pad, shown, currentlyActive);
        }
    }

    crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
    if (kit == NULL) {
        if (lastKit != NULL) {
            LV_LOG_INFO("Kit became NULL");
        }
        return;
    }
    if (lastKit != kit) { // kit changed
        LV_LOG_INFO("Kit changed: %s (previous: %s)", kit->name.c_str(),
                    lastKit ? lastKit->name.c_str() : "NULL");
        lv_subject_copy_string(&s_kit_name, kit->name.c_str());
        kit_pitch_show();

        if (buttonFrame) lv_obj_invalidate(buttonFrame);
        for (uint8_t n = 0; n < KIT_PADS; n++)
        {
            auto color = RgbColor(HtmlColor(kit->pads[n].color));
            auto color_pressed = RgbColor(HtmlColor(kit->pads[n].color_pressed));
            crosspad::getPadLedController().setPadPressedColor(n, color_pressed);
            paint_pad(n, color, false);
        }
        auto* statusPtr = crosspad::getPlatformServices().status;
        if (statusPtr) statusPtr->keypadDirty = true; // force keypad refresh
        // PadManager needs the kit pads for the playback modes to work. It
        // paints them in the kit's colors as it takes them, which mid-swap
        // claimed every pad loaded before any was -- so the LEDs go back to
        // what the pads hold.
        crosspad::getPadManager().loadPadConfig(kit->pads, KIT_PADS);
        if (getPadColorManager().kitSwapActive()) {
            getPadColorManager().repaintKitSwap();
        } else {
            for (uint8_t n = 0; n < KIT_PADS; n++) {
                crosspad::getPadLedController().setPadColor(
                    n, RgbColor(HtmlColor(getPadColorManager().shownColor(n, kit->pads[n].color))));
            }
        }
        show_selected_pad(s_selectedPad);   // the chip takes the new kit's colour
    }
    lastKit = kit;
    if (kit) {
        for (uint8_t n = 0; n < 16; ++n) {
            // 0=one shot, 1=hold, 2=loop; an effect pad says which effect instead
            const crosspad::PadFxType fx = kit->pads[n].fx.type;
            const uint8_t mode = fx != crosspad::PadFxType::None ? 0x80 | static_cast<uint8_t>(fx)
                                                                 : kit->pads[n].playbackMode;
            if (mode != lastPlaybackMode[n] && padModeIndicators[n]) {
                /* The mode's one letter sits beside the number; an effect's name is as
                 * wide as the pad and goes above it, into the button's padding. */
                const bool isFx = fx != crosspad::PadFxType::None;
                lv_obj_align(padModeIndicators[n], isFx ? LV_ALIGN_TOP_MID : LV_ALIGN_TOP_LEFT, isFx ? 0 : CP_S(2),
                             isFx ? -lv_obj_get_style_pad_top(lv_obj_get_parent(padModeIndicators[n]), LV_PART_MAIN)
                                  : CP_S(1));
                switch (mode) {
                    case 0: // One Shot (default, no indicator)
                        lv_label_set_text(padModeIndicators[n], "");
                        break;
                    case 1: // Hold
                        lv_label_set_text(padModeIndicators[n], "H");
                        lv_obj_set_style_text_color(padModeIndicators[n], kText, 0);
                        break;
                    case 2: // Loop
                        lv_label_set_text(padModeIndicators[n], LV_SYMBOL_REFRESH);
                        lv_obj_set_style_text_color(padModeIndicators[n], kAccent, 0);
                        break;
                    default:
                        lv_label_set_text(padModeIndicators[n], crosspad::padFxShort(fx));
                        lv_obj_set_style_text_color(padModeIndicators[n], kText, 0);
                        break;
                }
                lastPlaybackMode[n] = mode;
            }
            const int8_t synth = kit->pads[n].synth && fx == crosspad::PadFxType::None ? 1 : 0;
            if (synth != lastPadSynth[n] && padSourceIndicators[n]) {
                lv_label_set_text(padSourceIndicators[n], synth ? "~" : "");
                lastPadSynth[n] = synth;
            }
        }
    }
    long now = portable_millis();

    if (now - lastTime > 100 && padIdxTime < 16 && crosspad::getPadManager().isPadPlaying(padIdxTime)) {
        lastTime = now;

        int elapsedMs = now - startPlayTime;
        int tenthsSeconds = (elapsedMs / 100) % 10;
        int seconds = (elapsedMs / 1000) % 60;
        int minutes = (elapsedMs / 1000) / 60;

        char totalTimeStr[24] = "";
        if (sampleInfoValid && currentSampleInfo.sampleRate > 0) {
            crosspad::KitInfo* kitP = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
            uint32_t startS = 0, endS = 0;
            if (kitP && (padIdxTime < KIT_PADS) && !kitP->pads[padIdxTime].samples.empty()) {
                uint8_t sIdx = currentSampleIndex[padIdxTime];
                if (sIdx >= kitP->pads[padIdxTime].samples.size()) sIdx = 0;
                startS = kitP->pads[padIdxTime].samples[sIdx].start;
                endS = kitP->pads[padIdxTime].samples[sIdx].end;
            }
            uint32_t totalSamples = 0;
            if (endS > startS) totalSamples = endS - startS;
            else totalSamples = currentSampleInfo.sampleCount; // fallback: whole file

            if (totalSamples > 0) {
                float totalMs = (float)totalSamples * 1000.0f / (float)currentSampleInfo.sampleRate;
                int totalTenths = ((int)totalMs / 100) % 10;
                int totalSec = ((int)totalMs / 1000) % 60;
                int totalMin = ((int)totalMs / 1000) / 60;
                snprintf(totalTimeStr, sizeof(totalTimeStr), " / %d:%02d:%01d", totalMin, totalSec, totalTenths);
            }
        }

        snprintf(time_str, sizeof(time_str), "%d:%02d:%01d%s", minutes, seconds, tenthsSeconds, totalTimeStr);
        LV_LOG_INFO("Time: %s", time_str);
        lv_subject_copy_string(&s_audio_time, time_str);
    }
    else if (now - lastTime > 2000) {
        // Reset the label after 2 s with no update.
        lv_subject_copy_string(&s_audio_time, "0:00:0");
    }

    /* The status bar's loading ring, the one the kit loader drives, says how
     * far the waveforms are too — otherwise the only way to know a pad had
     * arrived was to press it. The kit load owns the ring while it runs. */
    if (!kit_load_task_is_loading()) {
        static int lastRing = -2;
        const int ring = waveform_loader_progress();
        if (ring != lastRing) {
            lastRing = ring;
            crosspad_gui::statusbar_set_loading(ring);
        }
    }

    uint8_t pad = lv_subject_get_int(&s_pad_sampler);
    if ((int)pad - 1 != s_selectedPad) show_selected_pad((int)pad - 1);

    // A waveform the loader was asked for: redraw as soon as it is cached.
    // The cache generation, not a shared flag — the pad editor draws from the
    // same provider, and whichever view ticked first used to eat the flag and
    // leave the other one showing an empty box for good.
    static uint32_t lastDrawnWaveformGen = 0;
    const uint32_t waveformGen = waveform_cache_generation();
    if (waveformPending && waveformGen != lastDrawnWaveformGen
        && waveformCanvas && lastDisplayedPad > 0 && lastDisplayedSampleIdx != 255) {
        lastDrawnWaveformGen = waveformGen;
        waveformPending = false;   // the provider sets it again on a miss
        waveform_view_load(waveformCanvas, lastDisplayedPad - 1, lastDisplayedSampleIdx);
    }

    if (pad > 0) {
        crosspad::KitInfo* kit2 = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (kit2 != nullptr && (pad - 1) < KIT_PADS && !kit2->pads[pad - 1].synth
            && !kit2->pads[pad - 1].fx.any() && !kit2->pads[pad - 1].samples.empty()) {
            uint8_t sampleIdx = currentSampleIndex[pad - 1];
            if (sampleIdx >= kit2->pads[pad - 1].samples.size()) {
                sampleIdx = 0; // Fall back to first sample if index is out of range
            }

            if (pad != lastDisplayedPad || sampleIdx != lastDisplayedSampleIdx) {
                lastDisplayedPad = pad;
                lastDisplayedSampleIdx = sampleIdx;

                lv_subject_set_int(&s_audio_idx, sampleIdx + 1); // Display is 1-based

                std::string samplePath = kit2->pads[pad - 1].samples[sampleIdx].sample;
                if (samplePath.size() > 9 && samplePath.substr(0, 9) == "/crosspad") {
                    size_t lastSlash = samplePath.rfind('/');
                    if (lastSlash != std::string::npos) {
                        samplePath = "../" + samplePath.substr(lastSlash + 1);
                    }
                }
                lv_subject_copy_string(&s_audio_name, samplePath.c_str());

                if (waveformCanvas) {
                    waveform_view_set_reversed(waveformCanvas, kit2->pads[pad - 1].reverse);
                    waveform_view_load(waveformCanvas, pad - 1, sampleIdx);

                    if (sampleInfoValid && currentSampleInfo.sampleCount > 0) {
                        uint32_t startS = kit2->pads[pad - 1].samples[sampleIdx].start;
                        uint32_t endS = kit2->pads[pad - 1].samples[sampleIdx].end;
                        uint32_t totalSamples = currentSampleInfo.sampleCount;

                        if (endS == 0 || endS > totalSamples) endS = totalSamples;

                        float startNorm = totalSamples > 0 ? (float)startS / (float)totalSamples : 0.0f;
                        float endNorm = totalSamples > 0 ? (float)endS / (float)totalSamples : 1.0f;

                        waveform_view_set_markers(waveformCanvas, startNorm, endNorm);
                    }
                }
            } else if (waveformCanvas && sampleInfoValid
                       && currentSampleInfo.sampleCount > 0) {
                /* Same pad, but its trim or its reverse may have changed --
                 * the editor writes them straight into the kit, and this panel
                 * is what you look at when you come back out of it. Redrawn
                 * only when they actually change. */
                static uint32_t lastStart = 0xFFFFFFFFu;
                static uint32_t lastEnd   = 0xFFFFFFFFu;
                static bool     lastRev   = false;
                const uint32_t startS = kit2->pads[pad - 1].samples[sampleIdx].start;
                const uint32_t endS   = kit2->pads[pad - 1].samples[sampleIdx].end;
                const bool     rev    = kit2->pads[pad - 1].reverse;
                if (startS != lastStart || endS != lastEnd || rev != lastRev) {
                    if (rev != lastRev) {
                        lastRev = rev;
                        waveform_view_set_reversed(waveformCanvas, rev);
                        waveform_view_load(waveformCanvas, pad - 1, sampleIdx);
                    }
                    lastStart = startS;
                    lastEnd   = endS;
                    const uint32_t total = currentSampleInfo.sampleCount;
                    uint32_t e = (endS == 0 || endS > total) ? total : endS;
                    waveform_view_set_markers(waveformCanvas,
                                              total ? (float)startS / (float)total : 0.0f,
                                              total ? (float)e / (float)total : 1.0f);
                }
            }
        } else {
            /* No sample to show: a pad with none, or one that plays the drum
             * synth -- named by its sound, not by the samples it keeps. The
             * name, not the pad, decides the redraw: the pad editor switches a
             * pad's source, or its preset, under the same pad. */
            static char lastNoSample[24] = "";
            char name[24];
            const crosspad::Pad* sp = (kit2 && (pad - 1) < KIT_PADS) ? &kit2->pads[pad - 1] : nullptr;
            if (sp && sp->fx.any()) {
                /* An effect: where it goes, and whether it is there. */
                const crosspad::PadFx& f = sp->fx;
                snprintf(name, sizeof(name), "%s %u %s %s", crosspad::padFxLabel(f.type), f.hz ? f.hz : f.ms,
                         f.hz ? "Hz" : "ms", getSamplerPadLogic().fxOn(pad - 1) ? "ON" : "OFF");
            }
            else if (sp && sp->synth) snprintf(name, sizeof(name), "SYNTH %s", crosspad::drumPresetLabel(sp->drum.preset));
            else                 snprintf(name, sizeof(name), "No sample");
            const bool same = pad == lastDisplayedPad && lastDisplayedSampleIdx == 255
                              && strcmp(name, lastNoSample) == 0;
            if (!same) {
                snprintf(lastNoSample, sizeof(lastNoSample), "%s", name);
                lastDisplayedPad = pad;
                lastDisplayedSampleIdx = 255; // Reset sample index
                lv_subject_set_int(&s_audio_idx, 0);
                lv_subject_copy_string(&s_audio_name, name);
                if (waveformCanvas) waveform_view_clear(waveformCanvas);
            }
        }
    } else if (pad == 0 && lastDisplayedPad != 0) {
        lastDisplayedPad = 0;
        lastDisplayedSampleIdx = 255; // Reset sample index tracking
        lv_subject_set_int(&s_audio_idx, 0);
        lv_subject_copy_string(&s_audio_name, "Press any pad");

        if (waveformCanvas) {
            waveform_view_clear(waveformCanvas);
        }
    }

    if (waveformCanvas) {
        if (padIdxTime < 16 && crosspad::getPadManager().isPadPlaying(padIdxTime)) {
            if (infoPath[0] == '\0' || (lastDisplayedPad > 0)) {
                crosspad::KitInfo* kitP2 = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
                if (kitP2 && padIdxTime < KIT_PADS && !kitP2->pads[padIdxTime].samples.empty()) {
                    uint8_t sIdx = currentSampleIndex[padIdxTime];
                    if (sIdx >= kitP2->pads[padIdxTime].samples.size()) sIdx = 0;
                    /* Length and rate from what the waveform's loader read off
                     * the file, not from the file: this runs at every refresh
                     * while a pad sounds (pad_wave()). */
                    const WaveformCacheEntry* e = pad_wave(*kitP2, padIdxTime, sIdx);
                    if (e && e->srcFrames && e->srcSampleRate &&
                        (infoPath[0] == '\0' || strcmp(infoPath, e->filename) != 0)) {
                        currentSampleInfo = SampleInfo{};
                        currentSampleInfo.sampleCount = e->srcFrames;
                        currentSampleInfo.sampleRate  = e->srcSampleRate;
                        sampleInfoValid = true;
                        strncpy(infoPath, e->filename, sizeof(infoPath) - 1);
                        infoPath[sizeof(infoPath) - 1] = '\0';
                    } else if (!e) {
                        sampleInfoValid = false;
                        infoPath[0] = '\0';
                    }
                }
            }

            float progress = 0.0f;
            if (sampleInfoValid && currentSampleInfo.sampleRate > 0) {
                crosspad::KitInfo* kitP = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
                uint32_t startS = 0, endS = 0;
                double ratio = 1.0;   // a pitched pad plays faster or slower (varispeed)
                if (kitP && (padIdxTime < KIT_PADS) && !kitP->pads[padIdxTime].samples.empty()) {
                    ratio = crosspad::SliceMath::pitchRatio(kitP->pads[padIdxTime].pitch);
                    uint8_t sIdx = currentSampleIndex[padIdxTime];
                    if (sIdx >= kitP->pads[padIdxTime].samples.size()) sIdx = 0;
                    startS = kitP->pads[padIdxTime].samples[sIdx].start;
                    endS = kitP->pads[padIdxTime].samples[sIdx].end;
                }
                uint32_t totalSamples = 0;
                if (endS > startS) totalSamples = endS - startS;
                else totalSamples = currentSampleInfo.sampleCount; // fallback: whole file

                if (totalSamples > 0) {
                    float totalMs = (float)((double)totalSamples * 1000.0 / currentSampleInfo.sampleRate / ratio);
                    int elapsedMs = now - startPlayTime;
                    if (elapsedMs < 0) elapsedMs = 0;
                    progress = totalMs > 1.0f ? (float)elapsedMs / totalMs : 0.0f;
                    if (progress < 0.0f) progress = 0.0f;
                    if (progress > 1.0f) progress = 1.0f;

                    lastPlayheadProgress = progress;
                }
            }

            waveform_view_set_playhead(waveformCanvas, progress);
        } else {
            waveform_view_set_playhead(waveformCanvas, -1.0f); // hide playhead
        }
    }
}

// ── Shared logic objects (must precede sampler_panel_create) ───────────
static SamplerPadLogic g_samplerPadLogic;
static PadColorManager g_padColorManager;
static KitOrchestrator g_kitOrchestrator;

/// Where the panel is, for a computer that shows it (crosspad-gui twin/place.h).
static void place(crosspad_gui::Place& p)
{
    using Levels = SamplerPadLogic::Levels;
    enum Editor { None, OfPads, OfPitch };
    auto& logic = getSamplerPadLogic();
    int pad = lv_subject_get_int(&s_pad_sampler) - 1, view = (int)waveformDisplayMode;
    int levels = (int)logic.levels(), source = logic.sixteenLevelsSource();
    bool full = logic.fullLevel(), asking = g_saveConfirmDialog != NULL;
    int editor = pad_editor_is_open() ? OfPads : pitched_editor_is_open() ? OfPitch : None;
    p.num(pad, -1, KIT_PADS - 1);
    p.num(view, 0, (int)WaveformDisplayMode::Spectrum);
    p.flag(full);
    p.num(levels, 0, (int)Levels::Pitch);
    p.num(source, 0, KIT_PADS - 1);
    p.flag(asking);
    p.num(editor, None, OfPitch);
    if (editor == OfPads) {
        const PadEditorPlace at(p);
        if (!p.arrived()) return;
        if (pitched_editor_is_open()) pitched_editor_destroy();
        lv_subject_set_int(&s_pad_sampler, at.pad + 1);
        if (!pad_editor_is_open()) pad_editor_create(g_parentContainer, nullptr);
        at.show(p);
    } else if (editor == OfPitch) {
        const PitchedEditorPlace at(p);
        if (!p.arrived()) return;
        pad_editor_close();
        if (!pitched_editor_is_open()) pitched_editor_create(g_parentContainer);
        at.show(p);
    } else {
        if (!p.arrived()) return;
        pad_editor_close();
        pitched_editor_destroy();
    }
    lv_subject_set_int(&s_pad_sampler, pad + 1);
    logic.setFullLevel(full);
    if ((int)logic.levels() != levels || logic.sixteenLevelsSource() != source) logic.setLevels((Levels)levels, (uint8_t)source);
    perf_modes_sync();
    if (view != (int)waveformDisplayMode) {
        sync_engine_view();
        waveformDisplayMode = (WaveformDisplayMode)view;
        apply_waveform_display_mode();
    }
    if (asking != (g_saveConfirmDialog != NULL)) {
        if (!asking) ui_modal_confirm_dismiss(g_saveConfirmDialog, false);
        else if (!sampler_panel_confirm_exit()) p.later();       // the edits are on their way
    }
}

lv_obj_t * sampler_panel_create(lv_obj_t *parent, void (*onBack)())
{
    s_on_back = onBack;
    g_parentContainer = NULL;
    appIsDestroying = false;

    // Waveform data provider, reading the cache the loader task fills.
    waveform_view_set_provider([](uint8_t padIdx, uint8_t sampleSlot,
                                  int16_t* outData, uint32_t maxSamples,
                                  uint32_t* actualSamples, void* /*userData*/) {
        *actualSamples = 0;

        auto* mgr = crosspad::getKitManager();
        auto* kit = mgr ? mgr->getCurrentKit() : nullptr;
        if (!kit || padIdx >= KIT_PADS) return WaveformStatus::NoSample;
        if (sampleSlot >= kit->pads[padIdx].samples.size()) return WaveformStatus::NoSample;

        // A cache miss is a request, not a blank -- and the loader, not this
        // thread, finds out which file the sample is (pad_wave()).
        WaveformCacheEntry* entry = pad_wave(*kit, padIdx, sampleSlot);
        if (!entry || !entry->valid || !entry->waveformData || entry->sampleCount == 0) {
            waveform_loader_request_pad(padIdx, sampleSlot);
            waveformPending = true;
            return WaveformStatus::Pending;
        }

        uint32_t count = entry->sampleCount < maxSamples ? entry->sampleCount : maxSamples;
        if (entry->sampleCount <= maxSamples) {
            memcpy(outData, entry->waveformData, count * sizeof(int16_t));
        } else {
            for (uint32_t i = 0; i < maxSamples; i++) {
                uint32_t srcIdx = (uint64_t)i * entry->sampleCount / maxSamples;
                outData[i] = entry->waveformData[srcIdx];
            }
            count = maxSamples;
        }
        *actualSamples = count;
        return WaveformStatus::Ok;
    }, nullptr);
    g_sampler = crosspad_gui::nav_group_open();
    lv_obj_t * cont = lv_obj_create(parent);
    lv_obj_set_size(cont, CP_S(cp_unscale(lv_obj_get_content_width(parent))), CP_S(cp_unscale(lv_obj_get_content_height(parent))));
    lv_obj_center(cont);
    lv_obj_add_style(cont, &styleAppContainer, 0);
    lv_obj_set_style_bg_color(cont, kBg, 0);
    lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(cont, 0, 0);
    lv_obj_remove_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    g_parentContainer = cont;

    /* An area larger than the design's 320 x 200 (the simulator's 16:9
     * fullscreen): the rows take the width, the pads and the picture the
     * height, the keys stay at the bottom. Zero on the board. */
    const int32_t dW = LV_MAX(0, cp_unscale(lv_obj_get_content_width(parent)) - 320);
    const int32_t dH = LV_MAX(0, cp_unscale(lv_obj_get_content_height(parent)) - 200);

    /* The screen on the design's three bands (UX 2000 section 5.1): the
     * context row at y 34, the pads and the sound from y 60, the switches at
     * y 206. Placed, not stacked -- the gaps the design leaves are not equal,
     * which a flex column cannot say. In a body of its own, so the editors
     * opened over the panel (children of cont) still cover it whole.
     *
     * SMP_Y turns a screen y into a y inside the body, which begins under the
     * 30 px transport bar. */
#define SMP_Y(v) ((v) - 30)
    lv_obj_t * body = lv_obj_create(cont);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_layout(body, LV_LAYOUT_NONE);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);

    const size_t kit_name_len = 32;
    static char kit_name[kit_name_len];
    static char kit_name_prev[kit_name_len];
    lv_subject_init_string(&s_kit_name, kit_name, kit_name_prev, kit_name_len, "Kit name");
    lv_subject_init_int(&s_pad_sampler, 0);
    s_selectedPad = -1;

    /* -- where you are: the pad, and the kit --
     *
     * No back button. Back is the power button's click, which still raises
     * the save confirmation through the app's own back hook, and apps are
     * switched with MODE and a pad (UX 2000 section 2). The 30 px it held go
     * to the kit's name, which is the thing on this row worth reading. */
    lv_obj_t * top = make_row(body, 22);
    lv_obj_set_pos(top, CP_S(6), CP_S(SMP_Y(35)));
    lv_obj_set_width(top, CP_S(308 + dW));
    padChip = lv_obj_create(top);
    lv_obj_remove_style_all(padChip);
    style_button(padChip, 56, 22);
    lv_obj_remove_flag(padChip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(padChip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t * padChipLabel = lv_label_create(padChip);
    lv_obj_set_style_text_font(padChipLabel, &lv_font_montserrat_10, 0);
    lv_obj_center(padChipLabel);
    /* The kit's name opens the kit browser: what you are playing is where
     * you change it. In the accent, the one thing on the row to read. */
    pickKitBtn = make_button(top, 100, "", PickKit_button_cb);
    lv_obj_set_flex_grow(pickKitBtn, 1);
    lv_obj_set_style_text_color(pickKitBtn, kAccent, 0);
    lv_label_bind_text(lv_obj_get_child(pickKitBtn, 0), &s_kit_name, LV_SYMBOL_DIRECTORY "  %s");
    kitPitchBtn = lv_CreateEditableButton(top);
    style_button(kitPitchBtn, 48, 22);
    lv_obj_set_style_bg_color(kitPitchBtn, kAccent, LV_STATE_EDITED);   // lit while it turns
    lv_obj_set_style_text_color(kitPitchBtn, kInk, LV_STATE_EDITED);
    lv_obj_add_event_cb(kitPitchBtn, kit_pitch_cb, LV_EVENT_KEY, nullptr);
    lv_obj_add_event_cb(kitPitchBtn, kit_pitch_cb, LV_EVENT_CLICKED, nullptr);
    {
        lv_obj_t * l = lv_label_create(kitPitchBtn);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_10, 0);
        lv_label_set_text(l, "");
        lv_obj_center(l);
    }

    // -- the pads, and the sound of the last one --
    lv_obj_t * mid = make_row(body, 138 + dH);
    lv_obj_set_pos(mid, CP_S(6), CP_S(SMP_Y(62)));
    lv_obj_set_width(mid, CP_S(308 + dW));
    lv_obj_set_style_pad_column(mid, CP_S(5), 0);

    g_samplerPadEditorLogic = std::make_shared<PadEditorLogicHandler>();
    crosspad::getPadManager().registerPadLogic("Pad editor", g_samplerPadEditorLogic);

    static auto s_samplerLogic = std::shared_ptr<SamplerPadLogic>(&g_samplerPadLogic, [](SamplerPadLogic*){});
    crosspad::getPadManager().registerPadLogic("Sampler", s_samplerLogic);
    crosspad::getPadManager().setActivePadLogic("Sampler");

    // NULL callbacks: our own events are attached below.
    buttonFrame = createButtons(mid, NULL);
    /* Squares in the kit's colours on the dark, big enough for a finger:
     * 30 px and 3 between, which is what the width leaves beside the
     * waveform and the meter. */
    const int32_t kCellW = 31 + dH / 4, kCellH = 32 + dH / 4;   // the design's pad, 31 x 32
    constexpr int32_t kGap  = 2;
    if (buttonFrame) {
        lv_obj_set_size(buttonFrame, CP_S(4 * kCellW + 3 * kGap), CP_S(4 * kCellH + 3 * kGap));
        lv_obj_set_style_pad_all(buttonFrame, 0, 0);
        lv_obj_set_style_border_width(buttonFrame, 0, 0);
        uint32_t cnt = lv_obj_get_child_cnt(buttonFrame);
        for (uint32_t i = 0; i < cnt; ++i) {
            lv_obj_t * btn = lv_obj_get_child(buttonFrame, i);
            if (!btn) continue;
            lv_obj_set_size(btn, CP_S(kCellW), CP_S(kCellH));
            lv_obj_align(btn, LV_ALIGN_TOP_LEFT, CP_S((int32_t)(i % 4) * (kCellW + kGap)),
                         CP_S((int32_t)(i / 4) * (kCellH + kGap)));
            lv_obj_set_style_radius(btn, CP_S(5), 0);
            lv_obj_set_style_shadow_width(btn, 0, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
            lv_obj_add_event_cb(btn, Sampler_pad_event_cb, LV_EVENT_CLICKED, NULL);
        }
        for (int pad = 0; pad < 16; ++pad) {
            paint_pad(pad, crosspad::getPadManager().getPadColor((uint8_t)pad), false);
            int btnIndex = notes[pad] - 1; // button child index for this pad
            if (btnIndex >= 0 && btnIndex < (int)cnt) {
                lv_obj_t * btn = lv_obj_get_child(buttonFrame, btnIndex);
                if (btn && padModeIndicators[pad] == nullptr) {
                    padModeIndicators[pad] = lv_label_create(btn);
                    lv_label_set_text(padModeIndicators[pad], "");
                    lv_obj_set_style_text_font(padModeIndicators[pad], &lv_font_montserrat_10, 0);
                    lv_obj_set_style_text_color(padModeIndicators[pad], kText, 0);
                    lv_obj_align(padModeIndicators[pad], LV_ALIGN_TOP_LEFT, CP_S(2), CP_S(1));
                }
                if (btn && padSourceIndicators[pad] == nullptr) {
                    padSourceIndicators[pad] = lv_label_create(btn);
                    lv_label_set_text(padSourceIndicators[pad], "");
                    lv_obj_set_style_text_font(padSourceIndicators[pad], &lv_font_montserrat_14, 0);
                    lv_obj_set_style_text_color(padSourceIndicators[pad], kText, 0);
                    /* Aligned in the button's content area, which the theme's
                     * padding makes ~18 px of the 31: the padding is given back,
                     * so the mark sits in the corner, clear of the number. */
                    lv_obj_add_flag(padSourceIndicators[pad], LV_OBJ_FLAG_FLOATING);
                    lv_obj_align(padSourceIndicators[pad], LV_ALIGN_TOP_RIGHT,
                                 lv_obj_get_style_pad_right(btn, LV_PART_MAIN) - CP_S(2),
                                 -lv_obj_get_style_pad_top(btn, LV_PART_MAIN) - CP_S(4));
                }
            }
        }
        if (!padModeIndicatorsInitialized) {
            for (int k = 0; k < 16; ++k) { lastPlaybackMode[k] = 255; lastPadSynth[k] = -1; } // force update
            padModeIndicatorsInitialized = true;
        }
    }

    /* The sound: its file and the view (FILE, or the live scope) above the
     * picture, how far it has played under it. */
    lv_obj_t * sound = lv_obj_create(mid);
    lv_obj_remove_style_all(sound);
    lv_obj_set_height(sound, CP_S(4 * kCellH + 3 * kGap));
    lv_obj_set_flex_grow(sound, 1);
    lv_obj_set_flex_flow(sound, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(sound, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(sound, CP_S(4), 0);
    lv_obj_remove_flag(sound, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t * nameRow = make_row(sound, 12);
    lv_obj_t * fileLabel = lv_label_create(nameRow);
    static char audio_name[32];
    static char audio_name_prev[32];
    lv_subject_init_int(&s_audio_idx, 0);
    lastDisplayedPad = 0;
    lastDisplayedSampleIdx = 255;
    lv_subject_init_string(&s_audio_name, audio_name, audio_name_prev, 32, "Press any pad");
    lv_label_bind_text(fileLabel, &s_audio_name, NULL);
    lv_obj_set_style_text_font(fileLabel, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(fileLabel, kText, 0);
    lv_label_set_long_mode(fileLabel, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(fileLabel, 1);

    waveformModeLabel = lv_label_create(nameRow);
    lv_label_set_text_static(waveformModeLabel, "FILE");
    lv_obj_set_style_text_font(waveformModeLabel, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(waveformModeLabel, kAccent, 0);
    lv_obj_add_flag(waveformModeLabel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(waveformModeLabel, waveform_mode_click_cb, LV_EVENT_CLICKED, nullptr);

    lv_obj_t * wavePanel = lv_obj_create(sound);
    lv_obj_remove_style_all(wavePanel);
    const int32_t waveH = WAVEFORM_CANVAS_HEIGHT + 6 + (4 * kCellH + 3 * kGap - 134);
    lv_obj_set_size(wavePanel, CP_S(dW ? LV_PCT(100) : WAVEFORM_CANVAS_WIDTH + 6), CP_S(waveH));
    lv_obj_set_style_bg_color(wavePanel, kPanel, 0);
    lv_obj_set_style_bg_opa(wavePanel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(wavePanel, CP_S(6), 0);
    lv_obj_remove_flag(wavePanel, LV_OBJ_FLAG_SCROLLABLE);
    waveformCanvas = waveform_view_create(wavePanel);
    lv_obj_center(waveformCanvas);
    lv_obj_add_event_cb(waveformCanvas, waveform_mode_click_cb, LV_EVENT_CLICKED, nullptr);

    scopeView = nullptr;
    scopeW = WAVEFORM_CANVAS_WIDTH;
    scopeH = WAVEFORM_CANVAS_HEIGHT;
    ensure_scope_view();
    scopeSourceKind = -2;
    waveformDisplayMode = WaveformDisplayMode::File;

    lv_obj_t * timeLabel = lv_label_create(sound);
    static char audio_time[10];
    static char audio_time_prev[10];
    lv_subject_init_string(&s_audio_time, audio_time, audio_time_prev, 10, "0:00:0");
    lv_label_bind_text(timeLabel, &s_audio_time, NULL);
    lv_obj_set_style_text_font(timeLabel, &lv_font_montserrat_10, 0);
    lv_obj_set_style_text_color(timeLabel, kDim, 0);

    /* The level at the right edge, in Arrange's look -- a well of segments --
     * and as tall as the picture's panel; set level with it once laid out. */
    vuMeter = create_segment_meter(mid, waveH);

    /* On a larger area the picture's canvas keeps its 150 x 70 pixels (one
     * buffer, shared with the pad editor) and is drawn stretched over the
     * panel; a fine one is simply made the panel's size. */
    if (dW || dH) {
        lv_obj_update_layout(body);
        const int32_t pw = cp_unscale(lv_obj_get_width(wavePanel)) - 6, ph = waveH - 6;
        lv_obj_align(waveformCanvas, LV_ALIGN_TOP_LEFT, CP_S(3), CP_S(3));
        if (waveform_view_fine()) {
            lv_obj_set_size(waveformCanvas, CP_S(pw), CP_S(ph));
            // The scope over it, as large; its spectrum is 320 columns at most.
            if (scopeView) lv_obj_delete(scopeView);
            scopeView = nullptr;
            scopeW = LV_MIN(pw, 320);
            scopeH = ph;
            ensure_scope_view();
        } else {
            lv_obj_set_style_transform_pivot_x(waveformCanvas, 0, 0);
            lv_obj_set_style_transform_pivot_y(waveformCanvas, 0, 0);
            lv_obj_set_style_transform_scale_x(waveformCanvas, 256 * pw / WAVEFORM_CANVAS_WIDTH, 0);
            lv_obj_set_style_transform_scale_y(waveformCanvas, 256 * ph / WAVEFORM_CANVAS_HEIGHT, 0);
        }
    }

    // -- the switches, and the way into the pad --
    /* The design's key row: 28 px tall, 4 px apart, filling the width.
     * make_button() builds the 22 px chip the context row wants, so the three
     * keys are grown after it -- measured on the board, they sat 22 px tall
     * and centred at y 209 instead of filling 206..234. */
    lv_obj_t * bottom = make_row(body, 28);
    lv_obj_set_pos(bottom, CP_S(6), CP_S(SMP_Y(206) + dH));
    lv_obj_set_width(bottom, CP_S(308 + dW));
    lv_obj_set_style_pad_column(bottom, CP_S(4), 0);
    /* Performance switches: lit (the accent) while they hold. */
    fullLevelBtn = make_button(bottom, 80, "FULL LEVEL", [](lv_event_t *) {
        auto& logic = getSamplerPadLogic();
        logic.setFullLevel(!logic.fullLevel());
        perf_modes_sync();
    });
    lv_obj_set_flex_grow(fullLevelBtn, 1);
    /* 16 levels round: off, velocity, pitch, off. */
    levelsBtn = make_button(bottom, 80, "", [](lv_event_t *) {
        using Levels = crosspad_sampler::SamplerPadLogic::Levels;
        auto& logic = getSamplerPadLogic();
        const Levels next = logic.levels() == Levels::Off      ? Levels::Velocity
                          : logic.levels() == Levels::Velocity ? Levels::Pitch
                                                               : Levels::Off;
        logic.setLevels(next);
        perf_modes_sync();
    });
    lv_obj_set_flex_grow(levelsBtn, 1);
    levelsLabel = lv_obj_get_child(levelsBtn, 0);
    perf_modes_sync();

    /* Preview: play the kit's own preview.mid through the pads, looping, so a
     * kit can be auditioned without a host. Driven by an lv_timer rather than a
     * task -- see PreviewPlayer for why that is good enough. */
    previewBtn = make_button(bottom, 30, "", [](lv_event_t *) {
        auto& pp = crosspad_sampler::previewPlayer();
        if (pp.running()) { pp.stop(); preview_sync_label(); return; }
        crosspad::KitInfo * kit = crosspad::getKitManager()
                                    ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (!kit) return;
        /* Same resolver the artwork uses, so the mount prefix and the two kit
         * layouts are already handled. */
        const std::string path = crosspad::kitAssetPath(kit->path, "preview.mid");
        if (!pp.load(path.c_str(), kit->bpm)) {
            LV_LOG_WARN("no usable preview.mid for this kit");
            return;
        }
        pp.start(lv_tick_get());
        if (!previewTimer) {
            previewTimer = lv_timer_create([](lv_timer_t *) {
                crosspad_sampler::previewPlayer().poll(lv_tick_get());
            }, 10, nullptr);
        }
        preview_sync_label();
    });
    /* The timer outlives the click handler, so it has to die with the panel. */
    lv_obj_add_event_cb(previewBtn, [](lv_event_t * e) {
        (void)e;
        crosspad_sampler::previewPlayer().stop();
        if (previewTimer) { lv_timer_delete(previewTimer); previewTimer = nullptr; }
    }, LV_EVENT_DELETE, NULL);
    previewLabel = lv_obj_get_child(previewBtn, 0);
    preview_sync_label();
    /* Parked: the preview beat is off the bottom row for now. The player and
     * its timer still exist, so bringing the button back is a matter of
     * unhiding it. */
    lv_obj_add_flag(previewBtn, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t * editBtn = make_button(bottom, 80, "EDIT " LV_SYMBOL_RIGHT, [](lv_event_t * e) {
        LV_LOG_INFO("Opening pad editor");
        lv_obj_t * cont = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
        if (!cont) return;
        crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
        if (kit && kit->engine == crosspad::KitEngine::Pitched) {
            pitched_editor_create(cont);
        } else {
            pad_editor_create(cont, nullptr);
        }
    }, cont);
    lv_obj_set_flex_grow(editBtn, 1);
    for (lv_obj_t * k : {fullLevelBtn, levelsBtn, editBtn}) lv_obj_set_height(k, CP_S(28));

    /* The encoder: the kit, the switches, the editor -- in reading order. */
    lv_group_add_obj(g_sampler, pickKitBtn);
    lv_group_add_obj(g_sampler, kitPitchBtn);
    lv_group_add_obj(g_sampler, waveformModeLabel);
    crosspad_gui::nav_focus_ring(waveformModeLabel, kFocus);
    lv_obj_set_style_outline_pad(waveformModeLabel, CP_S(1), LV_STATE_FOCUS_KEY);   // round the text, not over it
    if (scopeView) lv_group_add_obj(g_sampler, scopeView);
    lv_group_add_obj(g_sampler, fullLevelBtn);
    lv_group_add_obj(g_sampler, levelsBtn);
    lv_group_add_obj(g_sampler, editBtn);

#undef SMP_Y
    show_selected_pad(-1);
    lv_obj_update_layout(cont);

    /* The row centres the meter; the name above the picture and the time under
     * it decide where the panel lands. */
    if (vuMeter) {
        lv_area_t wave, meter;
        lv_obj_get_coords(wavePanel, &wave);
        lv_obj_get_coords(vuMeter, &meter);
        lv_obj_set_style_translate_y(vuMeter, CP_S(wave.y1 - meter.y1), 0);
    }

    timerPad = lv_timer_create(check_pad_timer_cb, 50, NULL); // 50ms = 20fps
    lv_timer_ready(timerPad);

    auto* settingsPtr = crosspad::getPlatformServices().settings;
    if (settingsPtr) {
        settingsPtr->keypad.lightsOnNoteOff = true; // turn on feature
        settingsPtr->keypad.lightsOnNoteOn = true; // turn on feature
        g_prevNoteOffOnRelease = settingsPtr->keypad.noteOffOnRelease;
        settingsPtr->keypad.noteOffOnRelease = false;
    }

    crosspad::KitInfo * kit = crosspad::getKitManager() ? crosspad::getKitManager()->getCurrentKit() : nullptr;
    if (kit != NULL) {
        lv_subject_copy_string(&s_kit_name, kit->name.c_str());
    } else {
        lv_subject_copy_string(&s_kit_name, "No Kit");
    }
    kit_pitch_show();
    crosspad_gui::Place::set(place);

    return cont;
}

void sampler_panel_set_covered(bool covered)
{
    if (timerPad)     { if (covered) lv_timer_pause(timerPad);     else lv_timer_resume(timerPad); }
    /* Hidden objects do not invalidate, which is the only handle on the
     * meter: its timer lives in crosspad-gui and is not ours to pause. */
    if (vuMeter) {
        if (covered) lv_obj_add_flag(vuMeter, LV_OBJ_FLAG_HIDDEN);
        else         lv_obj_remove_flag(vuMeter, LV_OBJ_FLAG_HIDDEN);
    }
    if (covered) {
        if (scopeView) scope_view_set_active(scopeView, false);
        set_live_scope_capture(false);   // and the audio-side tap with it
    } else {
        apply_waveform_display_mode();   // puts the scope and its capture back
    }
}

void sampler_panel_destroy(lv_obj_t * panel)
{
    appIsDestroying = true;
    crosspad_gui::Place::clear(place);
    /* Before the group goes: the dialogs give the encoder back to it. */
    kit_convert_dialog_close();

    // "Sampler" stays registered on purpose — it is the system instrument
    // (sampler_service_init), so the pads keep playing after the app closes.
    // setActivePadLogic("") drops back to it instead of going silent.
    crosspad::getPadManager().setActivePadLogic("");
    crosspad::getPadManager().unregisterPadLogic("Pad editor");
    g_samplerPadEditorLogic.reset();

    crosspad_gui::nav_group_close(g_sampler);
    lv_subject_deinit(&s_pad_sampler);
    lv_subject_deinit(&s_kit_name);
    lv_subject_deinit(&s_audio_idx);
    lv_subject_deinit(&s_audio_name);
    lv_subject_deinit(&s_audio_time);
    lv_subject_deinit(&s_pWaveform);

    lv_timer_delete(timerPad);

    // These labels are children of the button frame about to be deleted;
    // left dangling, the timer callbacks write through freed memory.
    for (int i = 0; i < 16; ++i) {
        padModeIndicators[i] = nullptr;
        padSourceIndicators[i] = nullptr;
        lastPlaybackMode[i] = 255;
        lastPadSynth[i] = -1;
    }
    padModeIndicatorsInitialized = false;

    // Other globals into UI objects, to survive the async deletion.
    buttonFrame = nullptr;
    pickKitBtn = nullptr;
    kitPitchBtn = nullptr;
    fullLevelBtn = levelsBtn = levelsLabel = padChip = nullptr;
    s_selectedPad = -1;
    waveformCanvas = nullptr;
    waveformPlayhead = nullptr;
    waveformStartMarker = nullptr;
    waveformEndMarker = nullptr;
    waveformModeLabel = nullptr;
    if (scopeView) {
        scope_view_set_active(scopeView, false);
        set_live_scope_capture(false);
        scope_view_clear_source(scopeView);
    }
    scopeView = nullptr;
    vuMeter = nullptr;
    scopeSourceKind = -2;
    timerPad = nullptr;
    /* On the top layer, not in the panel: it would outlive it. */
    if (g_saveConfirmDialog) ui_modal_confirm_dismiss(g_saveConfirmDialog, false);

    g_parentContainer = nullptr;

    LV_LOG_INFO("Sampler GUI destroyed");

    if (panel) lv_obj_delete_async(panel);

    auto* settingsPtr = crosspad::getPlatformServices().settings;
    if (settingsPtr) {
        settingsPtr->keypad.lightsOnNoteOff = false; // reset the lights on note off setting
        settingsPtr->keypad.lightsOnNoteOn = false;  // reset
        settingsPtr->keypad.noteOffOnRelease = g_prevNoteOffOnRelease;
    }

    auto* statusPtr = crosspad::getPlatformServices().status;
    if (statusPtr) statusPtr->keypadDirty = true; // refresh the keypad RGB
}

// ── Accessors for shared logic objects ──────────────────────────────────

SamplerPadLogic& getSamplerPadLogic() { return g_samplerPadLogic; }
PadColorManager& getPadColorManager() { return g_padColorManager; }
KitOrchestrator& getKitOrchestrator() { return g_kitOrchestrator; }

} // namespace crosspad_sampler

#endif // USE_LVGL
