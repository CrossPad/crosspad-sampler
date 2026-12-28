// SPDX-License-Identifier: GPL-3.0-or-later
// The pad editor's info line is one line that ends in dots when its text is
// too long, and it is the screen's only guidance: a sentence must fit whole.
// Each one in src/ui/pad_editor_info.hpp is measured here in the line's font,
// and so is what the 44 px file button says.

#include <catch2/catch_test_macros.hpp>

#include "pad_editor_info.hpp"

#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace info = pad_editor_info;

namespace {

struct Line {
    const char* name;
    std::string text;
};

/// Every sentence: the formats with the widest numbers and labels they are
/// given, the file name still a "{}".
std::vector<Line> all_lines()
{
    lv_init();   // once is enough; again is harmless
    std::vector<Line> v;
#define FIXED(name, text) v.push_back({#name, text});
#define FORMAT(name, format, ...)                                        \
    {                                                                    \
        char b[200];                                                     \
        std::snprintf(b, sizeof(b), format __VA_OPT__(, ) __VA_ARGS__);  \
        v.push_back({#name, b});                                         \
    }
    PAD_EDITOR_INFO_FIXED(FIXED)
    PAD_EDITOR_INFO_FORMATS(FORMAT)
#undef FIXED
#undef FORMAT
    return v;
}

bool has_name(const std::string& line) { return line.find(info::kNameMark) != std::string::npos; }

const char kSample[] = "16.wav";                                // a factory kit's
const char kLongName[] = "rec_001_p+12k_h125_l8000_norm.wav";   // a take after FX and NORM

}  // namespace

TEST_CASE("the measure is the board's", "[info]")
{
    lv_init();
    /* v1.2.3 on the 310 px line: the empty pad's hint ended "... or the dr..." */
    CHECK_FALSE(info::fits("PAD 8 has no sample -- the file button picks one, or the drum synth."));
    CHECK(info::fits("PAD 8 has no sample -- the file button picks one, or the dr..."));
    /* The widest sentence that was whole on a board: COPY from PAD 16. */
    CHECK(info::width_of("COPY: hit the pad to copy PAD 16 onto -- COPY again to stop.") == info::kWidth);
    /* The file button: "pick ..." was what 44 px left of "pick a sample", and
     * "16.wav" lost its end. */
    CHECK(info::width_of(LV_SYMBOL_DIRECTORY " pick ...") <= info::kFileButton);
    CHECK(info::width_of(LV_SYMBOL_AUDIO " 16.wav") > info::kFileButton);
}

TEST_CASE("every sentence fits the line", "[info]")
{
    for (const Line& l : all_lines()) {
        const std::string shown = info::with_name(l.text, kSample);
        INFO(l.name << ": " << shown << " (" << info::width_of(shown.c_str()) << " px)");
        CHECK(info::fits(shown.c_str()));
        if (has_name(l.text)) CHECK(shown.find(kSample) != std::string::npos);   // the sample's name whole
    }
}

TEST_CASE("every pad, effect and preset fits", "[info]")
{
    lv_init();
    const char* effects[] = {"LOW PASS", "HIGH PASS", "DELAY", "TAPE STOP"};      // crosspad::padFxLabel
    const char* presets[] = {"KICK", "SNARE", "CH", "OH", "TOM", "CLAP", "CUSTOM"}; // crosspad::drumPresetLabel
    char b[200];
    for (int pad = 1; pad <= 16; ++pad) {
        std::snprintf(b, sizeof(b), info::kEmpty, pad);
        INFO(b);
        CHECK(info::fits(b));
        for (const char* e : effects) {
            std::snprintf(b, sizeof(b), info::kEffect, pad, e);
            INFO(b);
            CHECK(info::fits(b));
        }
        for (const char* p : presets) {
            std::snprintf(b, sizeof(b), info::kSynth, pad, p);
            INFO(b);
            CHECK(info::fits(b));
        }
    }
}

TEST_CASE("a long file name gives way to the words after it", "[info]")
{
    const std::string names[] = {kLongName, std::string(100, 'x') + ".wav"};
    for (const Line& l : all_lines()) {
        if (!has_name(l.text)) continue;
        const size_t at = l.text.find(info::kNameMark);
        const std::string before = l.text.substr(0, at), after = l.text.substr(at + 2);
        for (const std::string& name : names) {
            const std::string shown = info::with_name(l.text, name);
            INFO(l.name << ": " << shown);
            CHECK(info::fits(shown.c_str()));
            CHECK(shown.compare(0, before.size(), before) == 0);
            REQUIRE(shown.size() >= after.size());
            CHECK(shown.compare(shown.size() - after.size(), after.size(), after) == 0);
            if (shown.find(name) == std::string::npos) {
                /* Shortened: its start, "..", its end. */
                CHECK(shown.find(name.substr(0, 4)) != std::string::npos);
                CHECK(shown.find("..") != std::string::npos);
                CHECK(shown.find(name.substr(name.size() - 2) + after) != std::string::npos);
            }
        }
    }
}

TEST_CASE("with_name leaves the rest alone", "[info]")
{
    lv_init();
    CHECK(info::with_name("No name here.", "16.wav") == "No name here.");
    CHECK(info::with_name("{}  reading ...", "a.wav") == "a.wav  reading ...");
    CHECK(info::with_name("{}", "") == "");
    /* A name with a "%" or a "{}" of its own is text, not a format. */
    CHECK(info::with_name(info::kReading, "100%s{}.wav") == "100%s{}.wav  reading ...");
}

TEST_CASE("the file button's text fits the button", "[button]")
{
    lv_init();
    CHECK(info::width_of(info::kButtonPick) <= info::kFileButton);
    CHECK(info::width_of(info::kButtonSynth) <= info::kFileButton);

    const std::string note = LV_SYMBOL_AUDIO " ";
    /* A factory kit's samples are whole without their ".wav". */
    for (int n = 1; n <= 16; ++n) {
        const std::string stem = std::to_string(n);
        CHECK(info::button_name(stem + ".wav") == note + stem);
    }
    CHECK(info::button_name("kick.wav") == note + "kick");
    CHECK(info::button_name("noext") == note + "noext");
    CHECK(info::button_name(".a") == note + ".a");   // a name that is all extension stays

    const std::string names[] = {"16.wav", "kick.wav", "snare.wav", "808_kick_long.wav", kLongName,
                                 "WWWWWWWW.wav", "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87_g\xC4\x99\xC5\x9Bl\xC4\x85.wav",
                                 std::string(100, 'x') + ".wav"};
    for (const std::string& name : names) {
        const std::string shown = info::button_name(name);
        INFO(name << " -> " << shown << " (" << info::width_of(shown.c_str()) << " px)");
        CHECK(info::width_of(shown.c_str()) <= info::kFileButton);
        CHECK(shown.compare(0, note.size(), note) == 0);
        CHECK(shown.size() > note.size());   // something of the name is left
        if (shown != note + name.substr(0, name.find_last_of('.'))) {
            /* Cut: the name's start, then "..". */
            CHECK(shown.compare(shown.size() - 2, 2, "..") == 0);
            CHECK(name.compare(0, shown.size() - note.size() - 2, shown, note.size(), shown.size() - note.size() - 2) == 0);
        }
    }
    CHECK(info::button_name("808_kick_long.wav") != note + "808_kick_long");
}

TEST_CASE("the editor takes its sentences from the table", "[info]")
{
    /* A text written straight into the call is one this test never measures. */
    std::ifstream f(PAD_EDITOR_SOURCE);
    REQUIRE(f.good());
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string src = ss.str();
    const std::regex direct(R"((set_text\(s_info|\bsay\()[^;]*"[^"\n;]+")");
    std::smatch m;
    const bool found = std::regex_search(src, m, direct);
    INFO("a literal on the info line: " << (found ? m.str() : std::string()));
    CHECK_FALSE(found);
    /* ... and the info line is written through say() only. */
    const std::regex raw(R"([^_]set_text\(s_info)");
    const auto n = std::distance(std::sregex_iterator(src.begin(), src.end(), raw), std::sregex_iterator());
    CHECK(n == 2);   // say()'s two overloads
}
