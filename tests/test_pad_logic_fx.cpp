// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * Effect pads and the loop recorder's playback, on SamplerPadLogic under
 * crosspad-core's PadManager.
 *
 * A finger's presses are notes of the take, so a take holds hits of pads
 * that are effects -- plain ones, which its playback must leave alone, and
 * ones made under 16 levels, which are notes of the levels' source and must
 * sound whatever mode the pads are in when the loop comes round.
 */
#include <catch2/catch_test_macros.hpp>

#include "crosspad-sampler/SamplerPadLogic.hpp"
#include "crosspad-sampler/SamplerPlatformCallbacks.hpp"
#include "crosspad-sampler/logic/pad_color_manager.hpp"
#include "crosspad-sampler/ui/sampler_panel.hpp"

#include <crosspad/event/EventData.hpp>
#include <crosspad/event/SyncEventBus.hpp>
#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/led/ILedStrip.hpp>
#include <crosspad/midi/NullMidiOutput.hpp>
#include <crosspad/pad/PadAnimator.hpp>
#include <crosspad/pad/PadLedController.hpp>
#include <crosspad/pad/PadManager.hpp>
#include <crosspad/platform/CrosspadPlatformInit.hpp>
#include <crosspad/platform/IClock.hpp>
#include <crosspad/platform/PlatformServices.hpp>
#include <crosspad/settings/IKeyValueStore.hpp>
#include <crosspad/status/CrosspadStatus.hpp>

#include <memory>
#include <string>
#include <vector>

using crosspad::EventSource;
using crosspad::PadFx;
using crosspad::PadFxType;
using crosspad::PadLevels;
using crosspad::PadPerformance;
using crosspad_sampler::SamplerPadLogic;

// What the panel owns on the board.
namespace crosspad_sampler {
static SamplerPadLogic* g_logic = nullptr;
SamplerPadLogic& getSamplerPadLogic() { return *g_logic; }
PadColorManager& getPadColorManager() { static PadColorManager m; return m; }
}

namespace {

constexpr uint8_t kFxPad   = 12;   // delay, on while held
constexpr uint8_t kToggle  = 13;   // low pass, toggled
constexpr uint8_t kDrum    = 2;    // a pad that plays, the levels' source

struct Clock : crosspad::IClock {
    int64_t getTimeUs() override { return 0; }
};
struct Leds : crosspad::ILedStrip {
    void begin() override {}
    void setPixel(uint16_t, crosspad::RgbColor) override {}
    void refresh() override {}
    uint16_t getPixelCount() const override { return 16; }
};
struct Store : crosspad::IKeyValueStore {
    bool init() override { return true; }
    void saveBool(const char*, const char*, bool) override {}
    void saveU8(const char*, const char*, uint8_t) override {}
    void saveI32(const char*, const char*, int32_t) override {}
    bool readBool(const char*, const char*, bool d) override { return d; }
    uint8_t readU8(const char*, const char*, uint8_t d) override { return d; }
    int32_t readI32(const char*, const char*, int32_t d) override { return d; }
    void eraseAll() override {}
};

struct Kits : crosspad::IKitManager {
    crosspad::KitInfo kit;
    int      getKitCount() const override { return 1; }
    crosspad::KitInfo* getKit(int) override { return &kit; }
    crosspad::KitInfo* getCurrentKit() override { return &kit; }
    int      getCurrentKitId() const override { return 0; }
    void     setCurrentKitId(int) override {}
    bool     isLoading() const override { return false; }
    std::vector<crosspad::KitInfo> listKits(const std::string&) override { return {}; }
    crosspad::KitLoadResult loadKit(crosspad::KitInfo&) override { return {}; }
    bool saveKit(const crosspad::KitInfo&) override { return true; }
};

/// What the engine was told.
struct Heard {
    struct Hit { uint8_t pad; bool on; uint8_t velocity; EventSource source; };
    std::vector<Hit> hits;                    // SamplePlayback on the bus
    std::vector<std::pair<PadFxType, bool>> fx;   // player.setPadFx
    int hitsOn(uint8_t pad) const {
        int n = 0;
        for (const Hit& h : hits) n += h.on && h.pad == pad;
        return n;
    }
};
Heard* g_heard = nullptr;

void onPlayback(const void* data, crosspad::EventType, void*) {
    const auto* d = static_cast<const crosspad::SamplePlaybackData*>(data);
    g_heard->hits.push_back({d->note, d->isOn, d->velocity, d->source});
}

struct Rig {
    crosspad::SyncEventBus bus;
    Clock clock;
    Leds leds;
    crosspad::NullMidiOutput midi;
    crosspad::PadManager pads;
    crosspad::PadLedController ledController;
    crosspad::PadAnimator animator;
    crosspad::CrosspadStatus status;
    Store store;
    Kits kits;
    Heard heard;
    std::shared_ptr<SamplerPadLogic> logic = std::make_shared<SamplerPadLogic>();

    Rig() {
        crosspad::CrosspadPlatformConfig config;
        config.eventBus = &bus;
        config.clock = &clock;
        config.ledStrip = &leds;
        config.midiOutput = &midi;
        config.padManager = &pads;
        config.padLedController = &ledController;
        config.padAnimator = &animator;
        config.status = &status;
        config.kvStore = &store;
        config.padCount = 16;
        REQUIRE(crosspad::crosspad_platform_init(config));

        kits.kit.parsed = true;
        kits.kit.pads[kFxPad].fx = PadFx::defaults(PadFxType::Delay);
        kits.kit.pads[kFxPad].fx.toggle = false;
        kits.kit.pads[kToggle].fx = PadFx::defaults(PadFxType::LowPass);
        kits.kit.pads[kToggle].fx.toggle = true;
        crosspad::getPlatformServices().kitManager = &kits;

        g_heard = &heard;
        crosspad_sampler::g_logic = logic.get();
        crosspad_sampler::SamplerPlatformCallbacks cb;
        cb.player.setPadFx = [](const PadFx& fx, bool on) { g_heard->fx.emplace_back(fx.type, on); };
        crosspad_sampler::sampler_set_platform_callbacks(cb);
        bus.subscribe(crosspad::EventType::SamplePlayback, onPlayback, nullptr);

        pads.registerPadLogic("sampler", logic);
        pads.setBasePadLogic("sampler");
    }
    ~Rig() {
        crosspad::getPlatformServices().kitManager = nullptr;
        crosspad::crosspad_platform_reset();
        crosspad_sampler::sampler_set_platform_callbacks({});
        crosspad_sampler::g_logic = nullptr;
        g_heard = nullptr;
    }

    void take(uint8_t pad, uint8_t velocity, PadPerformance perf = {}) {
        pads.handlePadPress(pad, velocity, EventSource::SequencerCallback, perf);
    }
    void takeOff(uint8_t pad) { pads.handlePadRelease(pad, EventSource::SequencerCallback); }
};

PadPerformance levelsOf(uint8_t source, PadLevels mode = PadLevels::Velocity) {
    PadPerformance p;
    p.levels = mode;
    p.source = source;
    return p;
}

} // namespace

TEST_CASE("effect pad: a finger holds it on and lets it go", "[fx]") {
    Rig rig;
    rig.pads.handlePadPress(kFxPad, 100);
    CHECK(rig.logic->fxOn(kFxPad));
    CHECK(rig.heard.hits.empty());            // an effect pad plays nothing
    rig.pads.handlePadRelease(kFxPad);
    CHECK_FALSE(rig.logic->fxOn(kFxPad));
    REQUIRE(rig.heard.fx.size() == 2);
    CHECK(rig.heard.fx[0] == std::make_pair(PadFxType::Delay, true));
    CHECK(rig.heard.fx[1] == std::make_pair(PadFxType::Delay, false));
}

TEST_CASE("effect pad: a take's plain hit of it switches nothing and plays nothing", "[fx][take]") {
    Rig rig;
    rig.take(kFxPad, 100);
    CHECK_FALSE(rig.logic->fxOn(kFxPad));
    rig.takeOff(kFxPad);
    rig.take(kToggle, 100);
    rig.takeOff(kToggle);
    CHECK_FALSE(rig.logic->fxOn(kToggle));
    CHECK(rig.heard.fx.empty());
    CHECK(rig.heard.hits.empty());
}

TEST_CASE("effect pad: a take's note-off does not end the effect a finger holds", "[fx][take]") {
    Rig rig;
    rig.pads.handlePadPress(kFxPad, 100);
    REQUIRE(rig.logic->fxOn(kFxPad));

    // The loop comes round to the hit the finger recorded on this pad.
    rig.take(kFxPad, 100);
    CHECK(rig.logic->fxOn(kFxPad));
    rig.takeOff(kFxPad);
    CHECK(rig.logic->fxOn(kFxPad));
    CHECK(rig.heard.fx.size() == 1);          // on, and not told off

    rig.pads.handlePadRelease(kFxPad);        // the finger does end it
    CHECK_FALSE(rig.logic->fxOn(kFxPad));
    REQUIRE(rig.heard.fx.size() == 2);
    CHECK(rig.heard.fx[1] == std::make_pair(PadFxType::Delay, false));
}

TEST_CASE("effect pad: a part recorded in 16 levels sounds on its position with the mode off", "[fx][take]") {
    Rig rig;
    REQUIRE_FALSE(rig.logic->sixteenLevels());

    // Recorded under 16 levels of pad kDrum, on the pad that is an effect.
    rig.take(kFxPad, 103, levelsOf(kDrum));
    CHECK(rig.heard.hitsOn(kDrum) == 1);
    REQUIRE(rig.heard.hits.size() == 1);
    CHECK(rig.heard.hits[0].velocity == 103);
    CHECK_FALSE(rig.logic->fxOn(kFxPad));     // and still no effect from a take
    CHECK(rig.heard.fx.empty());
    rig.takeOff(kFxPad);
    CHECK(rig.heard.fx.empty());

    rig.take(kToggle, 55, levelsOf(kDrum, PadLevels::Pitch));
    CHECK(rig.heard.hitsOn(kDrum) == 2);
    CHECK_FALSE(rig.logic->fxOn(kToggle));
}

TEST_CASE("effect pad: a 16 levels part's hold-mode source is cut by the take's note-off", "[fx][take]") {
    Rig rig;
    rig.kits.kit.pads[kDrum].playbackMode = 1;
    rig.take(kFxPad, 103, levelsOf(kDrum));
    rig.takeOff(kFxPad);
    REQUIRE(rig.heard.hits.size() == 2);
    CHECK(rig.heard.hits[1].pad == kDrum);
    CHECK_FALSE(rig.heard.hits[1].on);
}

TEST_CASE("effect pad: a take's plain hit stays silent while the pads are in 16 levels", "[fx][take]") {
    Rig rig;
    rig.logic->setLevels(PadLevels::Velocity, kDrum);
    rig.take(kFxPad, 100);
    rig.takeOff(kFxPad);
    CHECK(rig.heard.hits.empty());            // not a note of an effect pad's own
    CHECK(rig.heard.fx.empty());
}

TEST_CASE("effect pad: under 16 levels a finger plays it as a level", "[fx]") {
    Rig rig;
    rig.logic->setLevels(PadLevels::Velocity, kDrum);
    rig.pads.handlePadPress(kFxPad, 100);
    CHECK(rig.heard.hitsOn(kDrum) == 1);
    CHECK_FALSE(rig.logic->fxOn(kFxPad));
    rig.pads.handlePadRelease(kFxPad);
    CHECK(rig.heard.fx.empty());
}

TEST_CASE("effect pad: a finger's hold survives 16 levels going on and ends with the finger", "[fx]") {
    Rig rig;
    rig.pads.handlePadPress(kFxPad, 100);
    rig.logic->setLevels(PadLevels::Velocity, kDrum);
    rig.pads.handlePadRelease(kFxPad);
    CHECK_FALSE(rig.logic->fxOn(kFxPad));
    REQUIRE(rig.heard.fx.size() == 2);
    CHECK(rig.heard.fx[1] == std::make_pair(PadFxType::Delay, false));
}
