// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file SamplerPadLogic.cpp
 * @brief IPadLogicHandler for the sampler: sample triggering, EventBus
 *        playback feedback, and kit pad colours on activation.
 */

#include "crosspad-sampler/SamplerPadLogic.hpp"
#include "crosspad-sampler/SamplerConfig.hpp"
#include "crosspad-sampler/SamplerPlatformCallbacks.hpp"
#include "crosspad-sampler/logic/pad_color_manager.hpp"
#include "crosspad-sampler/ui/sampler_panel.hpp"

#include <crosspad/event/EventData.hpp>
#include <crosspad/event/IEventBus.hpp>
#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/pad/PadLedController.hpp>
#include <crosspad/led/RgbColor.hpp>
#include <crosspad/midi/IMidiOutput.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/sequencer/SequencerController.hpp>
#include <crosspad/settings/CrosspadSettings.hpp>

namespace crosspad_sampler {

// ── Helpers ──────────────────────────────────────────────────────────────────

/// Convert a 24-bit RRGGBB uint32_t to RgbColor.
static crosspad::RgbColor colorFromUint32(uint32_t rrggbb) {
    uint8_t r = (rrggbb >> 16) & 0xFF;
    uint8_t g = (rrggbb >>  8) & 0xFF;
    uint8_t b = (rrggbb      ) & 0xFF;
    return crosspad::RgbColor(r, g, b);
}

/// The sampler is PadManager's *base* pad logic, so a handler exists from boot
/// and handlePadPress() returns before its own MIDI branch runs. The note is
/// emitted here instead, under the same keypad gating; routing stays with
/// MidiInputHandler behind getMidiOutput().
static bool padMidiEnabled() {
    auto* settings = crosspad::CrosspadSettings::getInstance();
    return settings && settings->keypad.enableKeypad;
}

/// Settings > MIDI > "Send CC": a pad sends a Control Change instead of a
/// note, the same way PadManager's default path does — controller = the
/// pad's note number, value = velocity on press (at least 1, so a press is
/// never read as a release) and 0 on release.
static bool padSendsCC() {
    auto* settings = crosspad::CrosspadSettings::getInstance();
    return settings && settings->keypad.sendCC;
}

/// What effect pad @p padIdx of the current kit switches; none for a pad that plays.
static crosspad::PadFx padFx(uint8_t padIdx) {
    crosspad::IKitManager* km = crosspad::getKitManager();
    const crosspad::KitInfo* kit = km ? km->getCurrentKit() : nullptr;
    return kit && kit->parsed && kit->playsOnSampler() ? kit->pads[padIdx].fx : crosspad::PadFx();
}

// ── Static event callbacks ────────────────────────────────────────────────────

void SamplerPadLogic::onSamplePlayback(const void* event_data,
                                        crosspad::EventType /*type*/,
                                        void* /*user_ctx*/) {
    auto* data = static_cast<const crosspad::SamplePlaybackData*>(event_data);
    if (data->note >= PAD_COUNT) return;

    crosspad::getPadLedController().notifyNotePlay(data->note, data->isOn);
}

void SamplerPadLogic::onNoteOn(const void* event_data,
                                crosspad::EventType /*type*/,
                                void* user_ctx) {
    // Reserved for future use (e.g. MIDI-driven visual feedback).
    (void)event_data;
    (void)user_ctx;
}

void SamplerPadLogic::onNoteOff(const void* event_data,
                                 crosspad::EventType /*type*/,
                                 void* user_ctx) {
    // Reserved for future use.
    (void)event_data;
    (void)user_ctx;
}

// ── IPadLogicHandler ─────────────────────────────────────────────────────────

void SamplerPadLogic::onActivate(crosspad::PadManager& padManager) {
    if (!subscribed_) {
        auto& bus = crosspad::getEventBus();

        samplePlaybackHandle_ = bus.subscribe(
            crosspad::EventType::SamplePlayback, onSamplePlayback, this);

        noteOnHandle_ = bus.subscribe(
            crosspad::EventType::NoteOn, onNoteOn, this);

        noteOffHandle_ = bus.subscribe(
            crosspad::EventType::NoteOff, onNoteOff, this);

        subscribed_ = true;
    }

    loadKitColors(padManager);
}

void SamplerPadLogic::onDeactivate(crosspad::PadManager& padManager) {
    if (subscribed_) {
        auto& bus = crosspad::getEventBus();

        if (samplePlaybackHandle_) { bus.unsubscribe(samplePlaybackHandle_); samplePlaybackHandle_ = nullptr; }
        if (noteOnHandle_)         { bus.unsubscribe(noteOnHandle_);          noteOnHandle_         = nullptr; }
        if (noteOffHandle_)        { bus.unsubscribe(noteOffHandle_);         noteOffHandle_        = nullptr; }

        subscribed_ = false;
    }

    clearFx(false);

    const crosspad::RgbColor neutral(50, 50, 50);
    for (int i = 0; i < PAD_COUNT; ++i) {
        padManager.setPadColor(i, neutral);
    }
}

void SamplerPadLogic::onPadPress(crosspad::PadManager& padManager,
                                  uint8_t padIdx,
                                  uint8_t velocity) {
    if (padIdx >= PAD_COUNT) return;

    /* Erase held in the sequencer: a player's hit only names the pad to take
     * out of the scene. The LED still answers, so you see which one went. The
     * loop's own playback is not a hit and keeps sounding -- silencing it too
     * turned held erase into a mute. */
    auto* seq = crosspad::getPlatformServices().sequencer;
    if (seq && seq->isErasing() &&
        padManager.pressSource(padIdx) != crosspad::EventSource::SequencerCallback) {
        padManager.notifyNoteOn(padIdx, velocity, /*fromSampler=*/true);
        return;
    }

    if (const crosspad::PadFx fx = padFx(padIdx); hitIsFx(padManager, padIdx, fx)) {
        if (padManager.pressSource(padIdx) != crosspad::EventSource::SequencerCallback) {
            fx_.press(padIdx, fx);
            applyFx(padIdx, fx);
        }
        padManager.notifyNoteOn(padIdx, velocity, /*fromSampler=*/true);
        return;
    }

    // The velocity is already post-curve (the STM32 applies the per-pad
    // response), so it passes through linearly — unless a performance mode
    // overrides it. Under 16 levels the pad hit only picks the level; what
    // sounds (and what goes out over MIDI) is the source pad -- at a velocity
    // of the ramp, or at a pitch of the scale. The pad hit still gets the
    // press feedback and the held state, so the LEDs light where the finger is.
    const crosspad::PadPerformance perf = pressPerformance(padManager, padIdx, velocity);
    const Note n = noteFor(perf, padIdx);
    const uint8_t soundPad = n.soundPad;
    const int8_t transpose = n.transpose;
    const uint8_t key = n.key;
    /* The source is the pad a finger hit last outside the levels -- not one a
     * take played. */
    if (perf.plain() && padManager.pressSource(padIdx) != crosspad::EventSource::SequencerCallback) {
        lastPad_ = padIdx;
    }

    /* A finger's hit goes straight into the engine, first of everything a
     * hit does: the event queue's task runs on the render's core at a low
     * priority, and under a dense pattern it was the longest wait between the
     * STM's note and the voice. The take's playback and notes from MIDI keep
     * the event -- their timing is the queue's, as it always was. */
    const auto& player = sampler_get_platform_callbacks().player;
    if (padManager.pressSource(padIdx) == crosspad::EventSource::PadManager && player.playPad &&
        player.playPad(padIdx, soundPad, velocity, transpose, key)) {
        crosspad::getPadLedController().notifyNotePlay(soundPad, true);
    } else {
        crosspad::getEventBus().postSamplePlayback(
            soundPad, /*wavIdx=*/0, /*isOn=*/true, crosspad::EventSource::App, velocity, transpose, key);
    }

    padManager.notifyNoteOn(padIdx, velocity, /*fromSampler=*/true);

    if (padMidiEnabled()) {
        const uint8_t note = midiNote(padManager, soundPad, transpose);
        const uint8_t channel = padManager.getPadChannel(soundPad);
        if (padSendsCC())
            crosspad::getMidiOutput().sendControlChange(note, velocity ? velocity : 1, channel);
        else
            crosspad::getMidiOutput().sendNoteOn(note, velocity, channel);
    }
}

void SamplerPadLogic::onPadTouch(crosspad::PadManager& padManager, uint8_t padIdx, bool touching) {
    if (padIdx >= PAD_COUNT) return;
    const auto& player = sampler_get_platform_callbacks().player;
    if (!touching) {
        if (player.disarmPad) player.disarmPad(padIdx);
        return;
    }
    if (!player.armPad) return;
    /* What onPadPress() will play for this finger, worked out the same way;
     * the velocity is the one thing not known, and nothing here needs it. */
    auto* seq = crosspad::getPlatformServices().sequencer;
    if (seq && seq->isErasing()) return;
    if (!sixteenLevels() && padFx(padIdx).any()) return;   // nothing will sound
    uint8_t velocity = 127;
    const Note n = noteFor(pressPerformance(padManager, padIdx, velocity), padIdx);
    player.armPad(padIdx, n.soundPad, n.transpose, n.key);
}

SamplerPadLogic::Note SamplerPadLogic::noteFor(const crosspad::PadPerformance& perf, uint8_t padIdx) const {
    Note n{padIdx, 0, crosspad::kSamplePlaybackOwnKey};
    if (!perf.plain()) n.soundPad = perf.source < PAD_COUNT ? perf.source : padIdx;
    if (perf.levels == Levels::Pitch) {
        n.transpose = levelTranspose(padIdx);
        n.key = static_cast<uint8_t>(kLevelsKey + padIdx);
    }
    return n;
}

void SamplerPadLogic::onPadRelease(crosspad::PadManager& padManager,
                                    uint8_t padIdx) {
    if (padIdx >= PAD_COUNT) return;
    /* A finger that never made a hit: whatever was armed for it goes. */
    if (padManager.pressSource(padIdx) == crosspad::EventSource::PadManager) {
        const auto& player = sampler_get_platform_callbacks().player;
        if (player.disarmPad) player.disarmPad(padIdx);
    }

    /* A held effect goes with its finger, whatever the pad is by now -- and
     * only with its finger: the finger's hits are notes of the take, and the
     * note-off of one played back is not the finger letting go. */
    const crosspad::PadFx fx = padFx(padIdx);
    if (padManager.pressSource(padIdx) != crosspad::EventSource::SequencerCallback &&
        fx_.release(padIdx)) {
        applyFx(padIdx, fx);
    }
    if (hitIsFx(padManager, padIdx, fx)) {
        padManager.notifyNoteOff(padIdx, /*fromSampler=*/true);
        return;
    }

    uint8_t velocity = 0;   // a release has none; the lookup wants somewhere to put it
    const crosspad::PadPerformance perf = pressPerformance(padManager, padIdx, velocity);
    const uint8_t soundPad = (!perf.plain() && perf.source < PAD_COUNT) ? perf.source : padIdx;
    const bool pitch = perf.levels == Levels::Pitch;
    const int8_t transpose = pitch ? levelTranspose(padIdx) : 0;
    const uint8_t key = pitch ? static_cast<uint8_t>(kLevelsKey + padIdx) : crosspad::kSamplePlaybackOwnKey;

    padManager.notifyNoteOff(padIdx, /*fromSampler=*/true);

    // Hold mode: the release has to tell the engine to cut playback. Before
    // the MIDI echo, as the press posts before its own: a USB send can wait
    // on a host that reads slowly.
    crosspad::IKitManager* kitMgr = crosspad::getKitManager();
    if (kitMgr) {
        crosspad::KitInfo* kit = kitMgr->getCurrentKit();
        if (kit && kit->parsed && kit->pads[soundPad].playbackMode == 1) {
            crosspad::getEventBus().postSamplePlayback(
                soundPad, /*wavIdx=*/0, /*isOn=*/false, crosspad::EventSource::App, 127, transpose, key);
        }
    }

    if (padMidiEnabled()) {
        const uint8_t note = midiNote(padManager, soundPad, transpose);
        const uint8_t channel = padManager.getPadChannel(soundPad);
        if (padSendsCC())
            crosspad::getMidiOutput().sendControlChange(note, 0, channel);
        else
            crosspad::getMidiOutput().sendNoteOff(note, /*velocity=*/0, channel);
    }
}

// ── Effect pads ──────────────────────────────────────────────────────────────

bool SamplerPadLogic::hitIsFx(crosspad::PadManager& padManager, uint8_t padIdx,
                              const crosspad::PadFx& fx) const {
    if (!fx.any()) return false;
    /* A plain hit of an effect pad is the effect's, and plays nothing. One
     * under 16 levels is a note of the levels' source: for a finger that is
     * the mode the pads are in, for a take's hit the mode it was recorded in
     * -- a part played in 16 levels over this pad sounds with the mode off,
     * and a recorded switch of the effect stays silent with the mode on. */
    uint8_t velocity = 0;   // the lookup wants somewhere to put it
    return pressPerformance(padManager, padIdx, velocity).plain();
}

void SamplerPadLogic::applyFx(uint8_t padIdx, const crosspad::PadFx& fx) {
    crosspad::PadFx f = fx;
    f.type = fx_.type(padIdx);            // as it was switched, should the kit have changed since
    const auto& player = sampler_get_platform_callbacks().player;
    if (player.setPadFx) {
        if (fx_.on(padIdx))             player.setPadFx(f, true);
        else if (!fx_.typeOn(f.type))   player.setPadFx(f, false);   // no other pad holds it
    }
    if (sixteenLevels() || !fx.any()) return;
    const uint32_t color = crosspad::getKitManager()->getCurrentKit()->pads[padIdx].color;   // fx is its
    crosspad::getPadLedController().setPadColor(
        padIdx, colorFromUint32(getPadColorManager().shownColor(padIdx, color)));
}

void SamplerPadLogic::clearFx(bool now) {
    fx_.clear();
    const auto& player = sampler_get_platform_callbacks().player;
    if (player.clearPadFx) player.clearPadFx(now);
}

// ── Performance modes ────────────────────────────────────────────────────────

void SamplerPadLogic::setLevels(Levels mode) {
    if (mode == levels_) return;
    /* From off, the pad hit last is the source; between the two levels it
     * stays the one it was. */
    if (levels_ == Levels::Off) levelsSource_ = lastPad_;
    levels_ = mode;
    refreshColors();
}

void SamplerPadLogic::refreshColors() {
    if (sixteenLevels()) loadLevelsColors();
    else                 loadKitColors(crosspad::getPadManager());
}

uint8_t SamplerPadLogic::midiNote(crosspad::PadManager& padManager, uint8_t pad, int8_t transpose) {
    const int note = static_cast<int>(padManager.getMidiNoteForPad(pad)) + transpose;
    return static_cast<uint8_t>(note < 0 ? 0 : (note > 127 ? 127 : note));
}

crosspad::PadPerformance SamplerPadLogic::performance(uint8_t padIdx, uint8_t& velocity) const {
    crosspad::PadPerformance p;
    p.levels = levels_;
    if (levels_ != Levels::Off) p.source = levelsSource_;
    if (levels_ == Levels::Velocity) velocity = levelVelocity(padIdx);
    else if (fullLevel_)             velocity = 127;
    return p;
}

crosspad::PadPerformance SamplerPadLogic::pressPerformance(crosspad::PadManager& padManager,
                                                           uint8_t padIdx, uint8_t& velocity) const {
    /* A take's hit carries what it sounded as, its velocity already resolved:
     * the modes are for fingers, and applied again they would turn a plain
     * part into sixteen levels of one pad. */
    if (padManager.pressSource(padIdx) == crosspad::EventSource::SequencerCallback) {
        return padManager.pressPerformance(padIdx);
    }
    return performance(padIdx, velocity);
}

void SamplerPadLogic::onPadPressure(crosspad::PadManager& /*padManager*/,
                                     uint8_t /*padIdx*/,
                                     uint8_t /*pressure*/) {
    // Reserved for future aftertouch use — no-op.
}

// ── Private helpers ───────────────────────────────────────────────────────────

void SamplerPadLogic::loadKitColors(crosspad::PadManager& padManager) {
    crosspad::IKitManager* kitMgr = crosspad::getKitManager();
    if (!kitMgr) return;

    crosspad::KitInfo* kit = kitMgr->getCurrentKit();
    if (!kit || !kit->parsed) return;

    if (sixteenLevels()) {
        loadLevelsColors();
        return;
    }

    auto& ledCtrl = crosspad::getPadLedController();
    const PadColorManager& shown = getPadColorManager();
    for (int i = 0; i < PAD_COUNT; ++i) {
        // Dark for a pad with nothing to play, red for one that did not load.
        ledCtrl.setPadColor(i, colorFromUint32(shown.shownColor(static_cast<uint8_t>(i), kit->pads[i].color)));
        ledCtrl.setPadPressedColor(i, colorFromUint32(kit->pads[i].color_pressed));
        // Playing: the pad's default colour, dimmed.
        ledCtrl.setPadPlayingColor(i, colorFromUint32(kit->pads[i].color).Dim(127));
    }
}

void SamplerPadLogic::loadLevelsColors() {
    crosspad::IKitManager* kitMgr = crosspad::getKitManager();
    crosspad::KitInfo* kit = kitMgr ? kitMgr->getCurrentKit() : nullptr;
    // No kit: a white ramp still says which pad plays how loud.
    const crosspad::RgbColor base = (kit && kit->parsed)
        ? colorFromUint32(kit->pads[levelsSource_].color) : crosspad::RgbColor(255, 255, 255);
    const crosspad::RgbColor pressed = (kit && kit->parsed)
        ? colorFromUint32(kit->pads[levelsSource_].color_pressed) : crosspad::RgbColor(255, 255, 255);

    auto& ledCtrl = crosspad::getPadLedController();
    for (uint8_t i = 0; i < PAD_COUNT; ++i) {
        // Dim() takes 0..255; the softest pad keeps a floor so it is not off.
        uint8_t brightness = static_cast<uint8_t>(40 + (215 * i) / (PAD_COUNT - 1));
        if (levels_ == Levels::Pitch) {
            /* A keyboard: the source's own note in every octave full, the
             * other naturals half, the sharps low. */
            const int semi = levelTranspose(i) % 12;
            const bool sharp = semi == 1 || semi == 3 || semi == 6 || semi == 8 || semi == 10;
            brightness = semi == 0 ? 255 : (sharp ? 40 : 130);
        }
        ledCtrl.setPadColor(i, base.Dim(brightness));
        ledCtrl.setPadPressedColor(i, pressed);
        ledCtrl.setPadPlayingColor(i, base.Dim(brightness / 2));
    }
}

} // namespace crosspad_sampler
