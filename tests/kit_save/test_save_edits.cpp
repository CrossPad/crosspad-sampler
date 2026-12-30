// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include "crosspad-sampler/logic/save_edits.hpp"

#include <crosspad/kit/PortableKitLoader.hpp>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace fs = std::filesystem;

namespace {

/// A card with the kits A and B, and what loads them.
struct Card {
    fs::path root = fs::temp_directory_path() / ("kit_save_" + std::to_string(std::random_device{}()));
    crosspad::PortableKitLoader kits{root.string()};
    Card()
    {
        for (const char* name : {"A", "B"}) {
            const fs::path dir = root / "crosspad/kits" / name;
            fs::create_directories(dir);
            std::ofstream(dir / "kit.json") << "{\"name\":\"" << name << "\",\"pads\":[]}";
        }
        kits.scanKits("/crosspad/kits");
    }
    ~Card() { std::error_code ec; fs::remove_all(root, ec); }
    crosspad::KitInfo* kit(const std::string& name)
    {
        for (int i = 0; i < kits.getKitCount(); ++i)
            if (kits.getKit(i)->name == name) return kits.getKit(i);
        return nullptr;
    }
    /// Nothing can be written over kit A while this folder is in the way.
    fs::path block() const { return root / "crosspad/kits/A/kit.json.tmp"; }
};

} // namespace

TEST_CASE("a kit the card did not take keeps its edits, over another kit's load too", "[kit][save]")
{
    Card card;
    crosspad::KitInfo* a = card.kit("A");
    REQUIRE(card.kits.loadKit(*a).success);
    a->pads[3].samples.emplace_back(uint8_t{3}, "kick.wav");
    a->pads[3].sampleCount = 1;
    a->pads[3].dirtyModified = true;

    fs::create_directories(card.block());
    CHECK_FALSE(crosspad_sampler::save_kit_edits(card.kits, *a));
    CHECK(a->pads[3].dirtyModified);

    REQUIRE(card.kits.loadKit(*card.kit("B")).success);
    card.kits.releaseRetiredKit();
    REQUIRE(a->pads[3].samples.size() == 1);

    fs::remove(card.block());
    CHECK(crosspad_sampler::save_kit_edits(card.kits, *a));
    CHECK_FALSE(a->pads[3].dirtyModified);
    crosspad::KitInfo saved;
    REQUIRE(card.kits.readKitCopy(a->path, saved));
    REQUIRE(saved.pads[3].samples.size() == 1);
    CHECK(saved.pads[3].samples[0].sample == "kick.wav");
}
