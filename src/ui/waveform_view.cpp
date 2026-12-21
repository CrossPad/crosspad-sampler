// SPDX-License-Identifier: GPL-3.0-or-later

#ifdef USE_LVGL

#include "crosspad-sampler/ui/waveform_view.hpp"
#include "crosspad-gui/design/cp_scale.h"
#include "crosspad-sampler/SamplerConfig.hpp"
#include "crosspad-sampler/SamplerPlatformCallbacks.hpp"
#include "crosspad-gui/crosspad_gui.h"

#include <crosspad/kit/IKitManager.hpp>
#include <crosspad/kit/KitInfo.hpp>
#include <crosspad/kit/KitPathUtils.hpp>
#include <crosspad/platform/PlatformServices.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <lvgl.h>

#include <crosspad-sampler/port/SamplerRtos.hpp>

namespace crosspad_sampler {

// ── Internal state ──────────────────────────────────────────────────────

static WaveformDataProvider s_provider  = nullptr;
static void*                s_userData  = nullptr;
static WaveformFileProvider s_fileProvider = nullptr;
static void*                s_fileUserData = nullptr;

/// PCM buffer used during waveform_view_load() — one sample per canvas pixel column.
static int16_t s_waveformBuf[WAVEFORM_CANVAS_WIDTH];

/// Canvas pixel buffer -- from PSRAM, on first use (attach_pixels()), shared
/// by the live views and given back with the last of them: 21 kB of the UI's
/// PSRAM, which the Mixer and the rest need more than a closed Sampler does.
static uint8_t* cbuf = nullptr;
static uint32_t s_liveViews = 0;

/// After the last view went: the canvas held the buffer until its own
/// teardown, which runs after the DELETE event, so the free waits a pass. A
/// view opened meanwhile keeps it.
static void release_pixels_if_unused(void*)
{
    if (s_liveViews || !cbuf) return;
    free(cbuf);   // sampler_alloc_big(): freed with free()
    cbuf = nullptr;
}

/* What is on screen while it says "loading". The view retries on its own
 * timer rather than waiting for whichever panel owns it to tick: a waveform
 * that lands has to appear without the pad being pressed again, and both the
 * sampler panel and the pad editor redraw on schedules of their own. */
static lv_obj_t*  s_pendingView  = nullptr;
static lv_timer_t* s_pendingTimer = nullptr;
static bool       s_pendingIsFile = false;
static uint8_t    s_pendingPad   = 0;
static uint8_t    s_pendingSlot  = 0;
static char       s_pendingPath[160] = {};

static constexpr uint32_t kPendingPollMs = 300;
/// A fine picture is read from the file in a few tens of ms.
static constexpr uint32_t kFinePollMs = 30;

static void pending_stop();
static void pending_poll_cb(lv_timer_t*);

static constexpr uint32_t CBUF_BYTES = LV_CANVAS_BUF_SIZE(WAVEFORM_CANVAS_WIDTH, WAVEFORM_CANVAS_HEIGHT, 16, 1);

/// Marker width, and the span a 0..1 position is mapped across: a marker sits
/// left-aligned on its column, so the last one it can occupy is width - 2.
static constexpr int32_t kMarkerW = 2;
static constexpr int32_t kSpan    = WAVEFORM_CANVAS_WIDTH - kMarkerW;

/* Where a view's trimmed region sits. The playhead is handed a position
 * inside *that* region -- the callers divide elapsed time by the trimmed
 * length, not by the file -- so progress 0 belongs under the start marker and
 * progress 1 under the end one. Two views exist at most (the sampler panel's
 * and the pad editor's); a third would simply travel the whole canvas. */
struct ViewBand { lv_obj_t* view; float start; float end; bool reversed; };
static ViewBand s_bands[4] = {};

static ViewBand* band_slot(lv_obj_t* view, bool create)
{
    for (auto& b : s_bands) if (b.view == view) return &b;
    if (!create) return nullptr;
    for (auto& b : s_bands) {
        if (!b.view) { b.view = view; b.start = 0.0f; b.end = 1.0f; b.reversed = false; return &b; }
    }
    return nullptr;
}

static void band_forget(lv_obj_t* view)
{
    for (auto& b : s_bands) if (b.view == view) b.view = nullptr;
}

// ── Helper: convert uint32_t 0xRRGGBB to lv_color_t ─────────────────────
static lv_color_t color_from_hex(uint32_t hex)
{
    return lv_color_make((hex >> 16) & 0xFF, (hex >> 8) & 0xFF, hex & 0xFF);
}

/* The canvas's pixels, attached once there is memory for them. Before the
 * first that works the view is an empty box: lv_canvas_set_buffer() asserts
 * on NULL, and it was handed one when the boot's update check, a kit load and
 * the Sampler opening had left PSRAM no 21 kB block -- an assert that never
 * returned, and a board dead until reset. Every load asks again. Never from
 * internal RAM on the board: that is what the audio tasks and the card live on. */
static bool attach_pixels(lv_obj_t* canvas)
{
    if (lv_canvas_get_draw_buf(canvas)) return true;
    if (!cbuf) {
        cbuf = static_cast<uint8_t*>(sampler_alloc_big(CBUF_BYTES));
        if (!cbuf) return false;
    }
    lv_canvas_set_buffer(canvas, cbuf, WAVEFORM_CANVAS_WIDTH, WAVEFORM_CANVAS_HEIGHT,
                         LV_COLOR_FORMAT_RGB565);
    return true;
}

// ── A display finer than the cache ──────────────────────────────────────
/* At a UI scale above 1 (the simulator on a large monitor) the view has
 * several times the cache's 150 columns, and draws the file's own lows and
 * highs into a canvas of its real size. At scale 1, and without the
 * platform's columns, none of this runs. */

bool waveform_view_fine()
{
    return cp_ui_scale() > 1.0f &&
           sampler_get_platform_callbacks().waveform.getWaveformColumns != nullptr;
}

/// A fine canvas's pixels, its own since each view has its own size; kept in
/// the canvas's user data and freed with it.
struct FinePixels { uint8_t* data = nullptr; int32_t w = 0, h = 0; };

static void fine_canvas_deleted(lv_event_t* e)
{
    FinePixels* px = static_cast<FinePixels*>(lv_event_get_user_data(e));
    /* The canvas holds the buffer until its teardown, which runs after this. */
    lv_async_call([](void* p) {
        FinePixels* dead = static_cast<FinePixels*>(p);
        free(dead->data);
        delete dead;
    }, px);
}

/// The canvas at the view's size in display pixels, or null with no memory.
static FinePixels* fine_canvas(lv_obj_t* view)
{
    lv_obj_t* canvas = lv_obj_get_child(view, 0);
    if (!canvas) return nullptr;
    lv_obj_update_layout(view);
    const int32_t w = lv_obj_get_width(view), h = lv_obj_get_height(view);
    if (w < 2 || h < 2) return nullptr;
    FinePixels* px = static_cast<FinePixels*>(lv_obj_get_user_data(canvas));
    if (!px) {
        px = new FinePixels;
        lv_obj_set_user_data(canvas, px);
        lv_obj_add_event_cb(canvas, fine_canvas_deleted, LV_EVENT_DELETE, px);
    }
    if (px->w != w || px->h != h) {
        uint8_t* data = static_cast<uint8_t*>(
            sampler_alloc_big(LV_CANVAS_BUF_SIZE(w, h, 16, LV_DRAW_BUF_STRIDE_ALIGN)));
        if (!data) return nullptr;
        lv_canvas_set_buffer(canvas, data, w, h, LV_COLOR_FORMAT_RGB565);
        free(px->data);
        *px = {data, w, h};
        lv_obj_set_size(canvas, w, h);
    }
    return px;
}

/* One column per pixel, from its lowest sample to its highest. A column that
 * does not reach its neighbour is stretched to it, so the picture is one line
 * however far it is zoomed, and the two end pixels are blended by how much of
 * them the column covers. */
static void draw_columns(lv_obj_t* view, const int16_t* lo, const int16_t* hi, int32_t cols)
{
    lv_obj_t* canvas = lv_obj_get_child(view, 0);
    const ViewBand* band = band_slot(view, false);
    const bool reversed = band && band->reversed;
    lv_canvas_fill_bg(canvas, color_from_hex(WAVEFORM_BG_COLOR), LV_OPA_COVER);
    const lv_draw_buf_t* px = lv_canvas_get_draw_buf(canvas);
    const int32_t h = static_cast<int32_t>(px->header.h);
    const lv_color_t ink = color_from_hex(WAVEFORM_WAVE_COLOR);
    const lv_color_t bg = color_from_hex(WAVEFORM_BG_COLOR);
    const uint16_t ink16 = lv_color_to_u16(ink);

    const float mid = h * 0.5f;
    const float scale = mid / 32768.0f;
    const float thin = std::max(1.0f, cp_ui_scale() * 0.45f);   // the least a column is tall

    float prevTop = 0, prevBot = 0;
    for (int32_t i = 0; i < cols; ++i) {
        float top = mid - hi[i] * scale, bot = mid - lo[i] * scale;
        if (bot - top < thin) {
            const float c = (top + bot) * 0.5f;
            top = c - thin * 0.5f;
            bot = c + thin * 0.5f;
        }
        const float ownTop = top, ownBot = bot;
        if (i && top > prevBot) top = prevBot;
        if (i && bot < prevTop) bot = prevTop;
        prevTop = ownTop;
        prevBot = ownBot;
        top = std::max(top, 0.0f);
        bot = std::min(bot, static_cast<float>(h));

        const int32_t x = reversed ? cols - 1 - i : i;
        const int32_t first = static_cast<int32_t>(top);
        const int32_t last = std::min(h - 1, static_cast<int32_t>(std::ceil(bot)) - 1);
        for (int32_t y = first; y <= last; ++y) {
            const float cover = std::min(bot, y + 1.0f) - std::max(top, static_cast<float>(y));
            uint16_t c = ink16;
            if (cover < 1.0f) {
                if (cover <= 0.0f) continue;
                c = lv_color_to_u16(lv_color_mix(ink, bg, static_cast<uint8_t>(cover * 255.0f)));
            }
            reinterpret_cast<uint16_t*>(px->data + y * px->header.stride)[x] = c;
        }
    }
    lv_obj_invalidate(canvas);
}

static WaveformStatus load_fine(lv_obj_t* view, const std::string& path)
{
    FinePixels* px = fine_canvas(view);
    if (!px) return WaveformStatus::NoSample;
    static std::vector<int16_t> lo, hi;
    lo.resize(px->w);
    hi.resize(px->w);
    const WaveColumnsStatus st = sampler_get_platform_callbacks().waveform.getWaveformColumns(
        path.c_str(), 0, 0, px->w, lo.data(), hi.data());
    if (st == WaveColumnsStatus::Ok) {
        draw_columns(view, lo.data(), hi.data(), px->w);
        return WaveformStatus::Ok;
    }
    lv_canvas_fill_bg(lv_obj_get_child(view, 0), color_from_hex(WAVEFORM_BG_COLOR), LV_OPA_COVER);
    return st == WaveColumnsStatus::Pending ? WaveformStatus::Pending : WaveformStatus::NoSample;
}

/// The file behind a pad's sample slot; empty when there is none.
static std::string pad_sample_path(uint8_t pad, uint8_t slot)
{
    auto* mgr = crosspad::getKitManager();
    auto* kit = mgr ? mgr->getCurrentKit() : nullptr;
    if (!kit || pad >= KIT_PADS || slot >= kit->pads[pad].samples.size()) return {};
    return crosspad::resolveKitSamplePath(kit->path, kit->pads[pad].samples[slot].sample);
}

/// Where a marker at @p norm of the sample's length goes, in display pixels.
static int32_t marker_x(lv_obj_t* view, float norm)
{
    if (!waveform_view_fine()) return CP_S(static_cast<int32_t>(norm * kSpan));
    return static_cast<int32_t>(norm * (lv_obj_get_width(view) - CP_S(kMarkerW)));
}

// ── Public API ──────────────────────────────────────────────────────────

void waveform_view_set_provider(WaveformDataProvider fn, void* userData)
{
    s_provider = fn;
    s_userData = userData;
}

void waveform_view_set_file_provider(WaveformFileProvider fn, void* userData)
{
    s_fileProvider = fn;
    s_fileUserData = userData;
}

lv_obj_t* waveform_view_create(lv_obj_t* parent)
{
    lv_obj_t* cont = lv_obj_create(parent);
    lv_obj_set_size(cont, CP_S(WAVEFORM_CANVAS_WIDTH), CP_S(WAVEFORM_CANVAS_HEIGHT));
    lv_obj_set_style_bg_color(cont, color_from_hex(WAVEFORM_BG_COLOR), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(cont, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(cont, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(cont, 0, LV_PART_MAIN);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cont, LV_OBJ_FLAG_CLICKABLE);

    // Canvas, child 0.
    ++s_liveViews;
    lv_obj_t* canvas = lv_canvas_create(cont);
    const bool hires = waveform_view_fine();
    if (!hires) attach_pixels(canvas);   // a fine canvas is sized when it is first drawn
    lv_obj_set_size(canvas, CP_S(WAVEFORM_CANVAS_WIDTH), CP_S(WAVEFORM_CANVAS_HEIGHT));
    lv_obj_align(canvas, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_clear_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    if (!hires) lv_canvas_fill_bg(canvas, color_from_hex(WAVEFORM_BG_COLOR), LV_OPA_COVER);
    /* The lines run the height of the view, which a caller may make taller
     * than the cache's picture where it is drawn fine. */
    const int32_t lineH = hires ? LV_PCT(100) : CP_S(WAVEFORM_CANVAS_HEIGHT);

    // Playhead, child 1.
    lv_obj_t* playhead = lv_obj_create(cont);
    lv_obj_set_size(playhead, CP_S(2), lineH);
    lv_obj_set_style_bg_color(playhead, color_from_hex(WAVEFORM_HEAD_COLOR), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(playhead, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(playhead, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(playhead, 0, LV_PART_MAIN);
    lv_obj_align(playhead, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(playhead, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(playhead, LV_OBJ_FLAG_CLICKABLE);

    // Start marker, child 2.
    lv_obj_t* startMarker = lv_obj_create(cont);
    lv_obj_set_size(startMarker, CP_S(2), lineH);
    lv_obj_set_style_bg_color(startMarker, color_from_hex(WAVEFORM_START_COLOR), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(startMarker, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(startMarker, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(startMarker, 0, LV_PART_MAIN);
    lv_obj_align(startMarker, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(startMarker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(startMarker, LV_OBJ_FLAG_CLICKABLE);

    // End marker, child 3.
    lv_obj_t* endMarker = lv_obj_create(cont);
    lv_obj_set_size(endMarker, CP_S(2), lineH);
    lv_obj_set_style_bg_color(endMarker, color_from_hex(WAVEFORM_END_COLOR), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(endMarker, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(endMarker, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(endMarker, 0, LV_PART_MAIN);
    lv_obj_align(endMarker, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_flag(endMarker, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(endMarker, LV_OBJ_FLAG_CLICKABLE);

    // "loading", child 4, over the canvas. The turning ring for this is the
    // status bar's, driven from the panel; the canvas only says what it is
    // waiting for. Hidden until a provider answers Pending.
    lv_obj_t* pending = lv_label_create(cont);
    lv_label_set_text(pending, "loading");
    lv_obj_set_style_text_color(pending, lv_color_hex(0x808080), LV_PART_MAIN);
    lv_obj_center(pending);
    lv_obj_add_flag(pending, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(pending, LV_OBJ_FLAG_CLICKABLE);

    // Everything outside start..end, children 5 and 6: the part of the file
    // that will not be heard, greyed rather than hidden so the trim can be
    // read against the whole sample. They never overlap the markers or the
    // playhead, which is why they may sit on top of them in the child order.
    for (int i = 0; i < 2; ++i) {
        lv_obj_t* dim = lv_obj_create(cont);
        lv_obj_set_size(dim, CP_S(1), lineH);
        lv_obj_set_style_bg_color(dim, color_from_hex(WAVEFORM_DIM_COLOR), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(dim, LV_OPA_80, LV_PART_MAIN);
        lv_obj_set_style_border_width(dim, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(dim, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(dim, 0, LV_PART_MAIN);
        lv_obj_align(dim, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_add_flag(dim, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(dim, LV_OBJ_FLAG_CLICKABLE);
    }

    // The poll holds a raw pointer to this view; its owner is free to delete
    // it at any time, and an app teardown does. So does the band table.
    lv_obj_add_event_cb(cont, [](lv_event_t* e) {
        lv_obj_t* target = (lv_obj_t*)lv_event_get_target(e);
        if (s_pendingView == target) pending_stop();
        band_forget(target);
        if (s_liveViews && --s_liveViews == 0) lv_async_call(release_pixels_if_unused, nullptr);
    }, LV_EVENT_DELETE, nullptr);

    return cont;
}

// Redraw the canvas from the first @p actualSamples entries of s_waveformBuf.
static void pending_stop()
{
    if (s_pendingTimer) { lv_timer_delete(s_pendingTimer); s_pendingTimer = nullptr; }
    s_pendingView = nullptr;
    s_pendingPath[0] = '\0';
}

/// Show or hide the "loading" label, child 4. An empty box means "this pad
/// holds nothing"; a waveform on its way says so instead. While it is up, a
/// timer re-asks the provider so the drawing replaces it by itself.
static void set_pending_label(lv_obj_t* waveformView, bool pending)
{
    lv_obj_t* label = lv_obj_get_child(waveformView, 4);
    if (label) {
        if (pending) lv_obj_remove_flag(label, LV_OBJ_FLAG_HIDDEN);
        else         lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    }

    if (!pending) {
        if (s_pendingView == waveformView) pending_stop();
        return;
    }

    s_pendingView = waveformView;
    if (!s_pendingTimer) {
        s_pendingTimer = lv_timer_create(pending_poll_cb, waveform_view_fine() ? kFinePollMs : kPendingPollMs, nullptr);
    }
}

static void draw_from_buffer(lv_obj_t* waveformView, uint32_t actualSamples)
{
    const ViewBand* band = band_slot(waveformView, false);
    const bool reversed = band && band->reversed;
    lv_obj_t* canvas = lv_obj_get_child(waveformView, 0);
    if (!canvas || !attach_pixels(canvas)) return;

    lv_canvas_fill_bg(canvas, color_from_hex(WAVEFORM_BG_COLOR), LV_OPA_COVER);

    if (actualSamples < 2) return;

    /* Into the pixels, not through lv_draw_line(): a line is a draw task, and
     * a column each was 150 allocations queued on the canvas's layer at once
     * -- the one that failed under an exhausted PSRAM asserted. A bar one
     * pixel wide needs no renderer. */
    const lv_draw_buf_t* px = lv_canvas_get_draw_buf(canvas);
    const uint16_t ink = lv_color_to_u16(color_from_hex(WAVEFORM_WAVE_COLOR));

    const int32_t midY  = WAVEFORM_CANVAS_HEIGHT / 2;
    const float   scale = static_cast<float>(midY) / 32768.0f;

    // One bar per column, -|peak| to +|peak|. Each cached sample is its
    // bin's abs-max, so mirroring it gives the usual symmetric envelope and
    // keeps transients visible in long bins, where a point-to-point line
    // only zigzagged near the midline.
    const uint32_t n = actualSamples < static_cast<uint32_t>(WAVEFORM_CANVAS_WIDTH)
                     ? actualSamples : static_cast<uint32_t>(WAVEFORM_CANVAS_WIDTH);
    for (uint32_t i = 0; i < n; ++i) {
        int16_t v   = s_waveformBuf[i];
        int32_t mag = static_cast<int32_t>((v < 0 ? -v : v) * scale);
        if (mag < 1) mag = 1;

        /* A reversed sample is drawn as it is heard: its end first. */
        int32_t x    = static_cast<int32_t>(reversed ? n - 1 - i : i);
        int32_t yTop = midY - mag;
        int32_t yBot = midY + mag;
        if (yTop < 0) yTop = 0;
        if (yBot > WAVEFORM_CANVAS_HEIGHT - 1) yBot = WAVEFORM_CANVAS_HEIGHT - 1;

        for (int32_t y = yTop; y <= yBot; ++y) {
            reinterpret_cast<uint16_t*>(px->data + y * px->header.stride)[x] = ink;
        }
    }

    lv_obj_invalidate(canvas);
}

void waveform_view_load(lv_obj_t* waveformView, uint8_t padIdx, uint8_t sampleSlot)
{
    if (!s_provider) { LV_LOG_WARN("waveform_view_load: no provider!"); return; }
    if (!lv_obj_get_child(waveformView, 0)) return;

    s_pendingIsFile = false;
    s_pendingPad    = padIdx;
    s_pendingSlot   = sampleSlot;

    if (waveform_view_fine()) {
        const std::string path = pad_sample_path(padIdx, sampleSlot);
        if (!path.empty()) {
            set_pending_label(waveformView, load_fine(waveformView, path) == WaveformStatus::Pending);
            return;
        }
    }

    // Fetch sample data downsampled to WAVEFORM_CANVAS_WIDTH columns.
    uint32_t actualSamples = 0;
    const WaveformStatus st = s_provider(padIdx, sampleSlot,
               s_waveformBuf, static_cast<uint32_t>(WAVEFORM_CANVAS_WIDTH),
               &actualSamples, s_userData);

    draw_from_buffer(waveformView, actualSamples);
    set_pending_label(waveformView, st == WaveformStatus::Pending);
}

void waveform_view_load_file(lv_obj_t* waveformView, const char* path)
{
    if (!s_fileProvider || !path || !path[0]) return;
    if (!lv_obj_get_child(waveformView, 0)) return;

    s_pendingIsFile = true;
    if (path != s_pendingPath) snprintf(s_pendingPath, sizeof(s_pendingPath), "%s", path);

    if (waveform_view_fine()) {
        set_pending_label(waveformView, load_fine(waveformView, path) == WaveformStatus::Pending);
        return;
    }

    uint32_t actualSamples = 0;
    const WaveformStatus st =
        s_fileProvider(path, s_waveformBuf, static_cast<uint32_t>(WAVEFORM_CANVAS_WIDTH),
                       &actualSamples, s_fileUserData);

    draw_from_buffer(waveformView, actualSamples);
    set_pending_label(waveformView, st == WaveformStatus::Pending);
}

static void pending_poll_cb(lv_timer_t*)
{
    lv_obj_t* view = s_pendingView;
    if (!view) { pending_stop(); return; }

    if (s_pendingIsFile) waveform_view_load_file(view, s_pendingPath);
    else                 waveform_view_load(view, s_pendingPad, s_pendingSlot);
}

void waveform_view_clear(lv_obj_t* waveformView)
{
    lv_obj_t* canvas = lv_obj_get_child(waveformView, 0);
    if (canvas && lv_canvas_get_draw_buf(canvas)) {
        lv_canvas_fill_bg(canvas, color_from_hex(WAVEFORM_BG_COLOR), LV_OPA_COVER);
    }

    if (s_pendingView == waveformView) pending_stop();

    if (ViewBand* b = band_slot(waveformView, false)) { b->start = 0.0f; b->end = 1.0f; }

    // Hide the markers, the playhead, the loading label and the dimming.
    for (int i = 1; i <= 6; ++i) {
        lv_obj_t* child = lv_obj_get_child(waveformView, i);
        if (child) {
            lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/// Place one dimming overlay, or hide it when it would be empty -- a trim that
/// starts at zero has nothing to grey on the left.
static void place_dim(lv_obj_t* dim, int32_t x, int32_t w)
{
    if (!dim) return;
    if (w <= 0) { lv_obj_add_flag(dim, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_set_size(dim, w, waveform_view_fine() ? LV_PCT(100) : CP_S(WAVEFORM_CANVAS_HEIGHT));
    lv_obj_align(dim, LV_ALIGN_LEFT_MID, x, 0);
    lv_obj_remove_flag(dim, LV_OBJ_FLAG_HIDDEN);
}

void waveform_view_set_reversed(lv_obj_t* waveformView, bool reversed)
{
    if (ViewBand* b = band_slot(waveformView, true)) b->reversed = reversed;
}

void waveform_view_set_markers(lv_obj_t* waveformView, float startNorm, float endNorm)
{
    if (startNorm < 0.0f) startNorm = 0.0f;
    if (endNorm   > 1.0f) endNorm   = 1.0f;
    if (endNorm   < startNorm) endNorm = startNorm;
    /* Reversed, the picture is mirrored: what is heard first -- the trim's
     * end -- is on the left, under the start marker. */
    if (const ViewBand* b = band_slot(waveformView, false); b && b->reversed) {
        const float s = 1.0f - endNorm;
        endNorm = 1.0f - startNorm;
        startNorm = s;
    }

    lv_obj_update_layout(waveformView);   // a fine view's width is where they go
    const int32_t startX = marker_x(waveformView, startNorm);
    const int32_t endX   = marker_x(waveformView, endNorm);

    lv_obj_t* startMarker = lv_obj_get_child(waveformView, 2);
    lv_obj_t* endMarker   = lv_obj_get_child(waveformView, 3);

    if (startMarker) {
        lv_obj_align(startMarker, LV_ALIGN_LEFT_MID, startX, 0);
        lv_obj_clear_flag(startMarker, LV_OBJ_FLAG_HIDDEN);
    }

    if (endMarker) {
        lv_obj_align(endMarker, LV_ALIGN_LEFT_MID, endX, 0);
        lv_obj_clear_flag(endMarker, LV_OBJ_FLAG_HIDDEN);
    }

    // Up to the start marker, and from the far side of the end one.
    const int32_t width = waveform_view_fine() ? lv_obj_get_width(waveformView) : CP_S(WAVEFORM_CANVAS_WIDTH);
    const int32_t past = endX + CP_S(kMarkerW);
    place_dim(lv_obj_get_child(waveformView, 5), 0, startX);
    place_dim(lv_obj_get_child(waveformView, 6), past, width - past);

    if (ViewBand* b = band_slot(waveformView, true)) { b->start = startNorm; b->end = endNorm; }
}

void waveform_view_set_playhead(lv_obj_t* waveformView, float position)
{
    lv_obj_t* playhead = lv_obj_get_child(waveformView, 1);
    if (!playhead) return;

    // Negative is how the callers say "not playing".
    if (position < 0.0f) { lv_obj_add_flag(playhead, LV_OBJ_FLAG_HIDDEN); return; }
    if (position > 1.0f) position = 1.0f;

    /* Progress is measured over the trimmed part, so it has to land there:
     * a sample trimmed to its second half starts under its start marker and
     * ends under the end one, not at the edges of the canvas. */
    float start = 0.0f, end = 1.0f;
    if (const ViewBand* b = band_slot(waveformView, false)) { start = b->start; end = b->end; }

    const float mapped = start + position * (end - start);
    lv_obj_align(playhead, LV_ALIGN_LEFT_MID, marker_x(waveformView, mapped), 0);
    lv_obj_clear_flag(playhead, LV_OBJ_FLAG_HIDDEN);
}

} // namespace crosspad_sampler

#endif // USE_LVGL
