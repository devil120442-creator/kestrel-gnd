// The HUD overlay track (ui/overlay_track.hpp) against the View that makes
// it: a scripted sequence - canopy idle, link up, a red link warning, the
// Dynamic HUD moving, Betaflight's OSD - is recorded from the View, and after
// every frame the reference decoder's composition of the samples so far is
// compared with what LVGL drew on the screen.
//
//   lvgl_overlay_test ASSETS                     the test (ctest)
//     [--fixture DIR]      also writes the samples (samples.bin, index.json)
//                          and a few compositions (PNG) for readers' tests
//     [--flight VIDEO]     instead, replays a recording's HUD (its
//                          VIDEO.telemetry.jsonl) and measures; AR9311 build
//     [--level N] [--sync-level N] [--strategy N] [--threaded 0|1]
//     [--compare-every N]
//
// The match must be exact, pixel for pixel and channel for channel, wherever
// the recorded layers alone are on screen (from 2 s after link-up: before,
// the idle screen, which is not recorded). One tolerance: two pixels both of
// alpha 2 or less (under 1 %, what LVGL itself takes for transparent) are the
// same. Those differ where LVGL blends a glyph box's empty pixels over a faint
// edge of the warning glow - its "over" with a transparent source clears a
// destination of alpha <= 2 - and the reader blends nothing where a layer is
// empty. Betaflight's glyphs, each over its own shadow, could round apart
// (two blends into the layer then one onto the screen); measured, they do not.
#include "ui_lvgl/display.hpp"
#include "ui_lvgl/view.hpp"
#include "ui/overlay_track.hpp"
#include "ui/controller.hpp"
#ifdef KESTREL_OVERLAY_FLIGHT
#include "dvr/telemetry_track.hpp"
#include "ui_lvgl/hud_protocol.hpp"
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"
#include <zlib.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace kestrel_ui;
namespace {
void check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
const char* kLayerNames[12] = {"hud0", "hud1", "hud2", "hud3", "hud4", "hud5", "hud6", "hud7",
                               "warn-top", "warn-bottom", "bf-osd", "clock"};
std::string layer_name(int id, const hud_ipc::Layout& layout) {
    if (id < 8 && size_t(id) < layout.regions.size()) {
        static const char* roles[] = {"hud", "left-wing", "right-wing", "status"};
        return std::string(roles[int(layout.regions[id].role) & 3]) + "(" + std::to_string(id) + ")";
    }
    return kLayerNames[id];
}
struct Collect final : overlay::Sink {
    overlay::Decoder decoder;
    struct Entry { uint64_t t; size_t offset, size; bool sync; };
    std::vector<Entry> index;
    std::vector<uint8_t> bytes;
    bool keep = false;
    std::string error;
    void sample(const uint8_t* b, size_t size, uint64_t t, bool sync) override {
        if (!decoder.apply(b, size) && error.empty()) error = decoder.error();
        index.push_back({t, bytes.size(), size, sync});
        if (keep) bytes.insert(bytes.end(), b, b + size);
    }
};
// Pixels that differ (beyond: not both of alpha <= 2).
struct Compare { size_t differ = 0, beyond = 0, faint = 0; int worst = 0; int x = -1, y = -1; uint32_t screen = 0, track = 0; };
Compare compare(const std::vector<uint32_t>& screen, const std::vector<uint32_t>& track, int w, int h) {
    Compare c;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t a = screen[size_t(y) * w + x], b = track[size_t(y) * w + x];
            if (a == b || !((a | b) >> 24)) continue;
            if ((a >> 24) <= 2 && (b >> 24) <= 2) { ++c.faint; continue; }
            int worst = 0;
            for (int s = 0; s < 32; s += 8) worst = std::max(worst, std::abs(int(a >> s & 255) - int(b >> s & 255)));
            ++c.differ;
            c.worst = std::max(c.worst, worst);
            if (!c.beyond) { c.x = x; c.y = y; c.screen = a; c.track = b; }
            ++c.beyond;
        }
    return c;
}
void write_png(const std::string& path, const std::vector<uint32_t>& argb, int w, int h) {
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    for (size_t i = 0; i < argb.size(); ++i) {
        const uint32_t p = argb[i];
        rgba[4 * i] = uint8_t(p >> 16); rgba[4 * i + 1] = uint8_t(p >> 8); rgba[4 * i + 2] = uint8_t(p); rgba[4 * i + 3] = uint8_t(p >> 24);
    }
    check(stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4) != 0, "PNG write failed: " + path);
}
struct Phase { std::string name; uint64_t from_us, to_us; };
struct Totals {
    uint64_t bytes = 0, samples = 0, frames = 0, changed = 0, capture_us = 0;
    std::array<uint64_t, 256> layers{};
};
void report(const std::string& title, const std::vector<Collect::Entry>& index, const std::vector<std::pair<uint64_t, overlay::Stats>>& marks,
            const std::vector<Phase>& phases, const hud_ipc::Layout& layout, const std::vector<std::pair<uint64_t, uint64_t>>& capture) {
    std::printf("== %s\n", title.c_str());
    auto stats_at = [&](uint64_t t) {
        overlay::Stats s;
        for (const auto& m : marks) if (m.first <= t) s = m.second;
        return s;
    };
    for (const auto& p : phases) {
        uint64_t bytes = 0, samples = 0, syncs = 0, sync_bytes = 0;
        for (const auto& e : index) if (e.t >= p.from_us && e.t < p.to_us) { bytes += e.size; ++samples; if (e.sync) { ++syncs; sync_bytes += e.size; } }
        uint64_t cap = 0, frames = 0;
        for (const auto& c : capture) if (c.first >= p.from_us && c.first < p.to_us) { cap += c.second; ++frames; }
        const auto a = stats_at(p.from_us), b = stats_at(p.to_us);
        const double secs = double(p.to_us - p.from_us) / 1e6;
        std::printf("  %-22s %5.1f s  %8.1f KB/s  samples %4llu/%4llu frames (%llu sync, %.1f KB each)  deflate %6.1f ms/s  capture %6.1f ms/s  raw %7.1f KB/s\n",
                    p.name.c_str(), secs, bytes / 1024.0 / secs, (unsigned long long)samples, (unsigned long long)frames,
                    (unsigned long long)syncs, syncs ? sync_bytes / 1024.0 / syncs : 0.0, (b.deflate_us - a.deflate_us) / 1000.0 / secs,
                    cap / 1000.0 / secs, (b.raw_bytes - a.raw_bytes) / 1024.0 / secs);
        std::printf("    by layer KB/s:");
        for (int id = 0; id < 12; ++id) {
            const uint64_t d = b.layer_bytes[id] - a.layer_bytes[id];
            if (d) std::printf(" %s %.1f", layer_name(id, layout).c_str(), d / 1024.0 / secs);
        }
        std::printf("\n");
    }
}
#ifdef KESTREL_OVERLAY_FLIGHT
// A recording made before bc3723b8 / e6d1a5bc has no tertiary reading in its
// panels (two texts after the fourth) and a Details flag after the first:
// today's decode_data refuses it. Put the texts in, empty; drop the flag.
std::vector<uint8_t> pre_tertiary(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out;
    size_t at = 0;
    auto copy = [&](size_t n) {
        if (at + n > in.size()) throw std::runtime_error("Truncated HUD packet");
        out.insert(out.end(), in.begin() + long(at), in.begin() + long(at + n)); at += n;
    };
    auto text = [&] { copy(2); copy(size_t(out[out.size() - 2] | out[out.size() - 1] << 8)); };
    copy(1); ++at; copy(5); text();
    for (int side = 0; side < 2; ++side) {
        copy(5 + 8 * 4);
        for (int i = 0; i < 4; ++i) text();
        out.insert(out.end(), {0, 0, 0, 0});
        for (int i = 0; i < 5; ++i) text();
    }
    copy(in.size() - at);
    return out;
}
HudData decode_recorded(const std::vector<uint8_t>& bytes) {
    try { return hud_ipc::decode_data(bytes); }
    catch (const std::exception&) { return hud_ipc::decode_data(pre_tertiary(bytes)); }
}
// As kestrel-export (app/ascent_export.cpp) feeds a recording's HUD to the View.
struct HudCache {
    std::shared_ptr<const media::TimedTelemetry> sample;
    std::vector<uint8_t> bytes;
    std::shared_ptr<const HudData> data;
};
void hud_sample(Model& m, HudCache& cache, std::shared_ptr<const media::TimedTelemetry> s, uint64_t us) {
    auto& b = m.backend;
    b.playback_position_us = us;
    b.playback_hud.reset();
    b.playback_osd_fresh = false;
    b.playback_dx = b.playback_dy = b.playback_bank = 0;
    b.playback_warning = 0;
    b.playback_clock.clear();
    if (s && s->sample.hud.empty()) s = cache.sample;
    if (!s || us < s->us || us - s->us > 2500000) return;
    const auto& sample = s->sample;
    if (s != cache.sample) {
        cache.sample = s;
        if (sample.hud != cache.bytes) {
            cache.data = std::make_shared<HudData>(decode_recorded(sample.hud));
            cache.bytes = sample.hud;
        }
    }
    b.playback_hud = cache.data;
    b.playback_grid = sample.grid;
    auto get = [&](const char* key) {
        const auto i = sample.values.find(key);
        return i == sample.values.end() ? 0. : i->second;
    };
    b.playback_osd_fresh = get("osd.fresh") != 0;
    b.playback_dx = std::clamp(get("motion.dx"), -1., 1.);
    b.playback_dy = std::clamp(get("motion.dy"), -1., 1.);
    b.playback_bank = std::clamp(get("motion.bank_rad"), -1., 1.);
    b.playback_warning = int(std::clamp(get("link.warning"), 0., 2.));
    const auto clock = sample.text.find("clock");
    if (clock != sample.text.end()) b.playback_clock = clock->second;
}
#endif
// A player's decoder (cropping): each layer's pixels only the box drawn on,
// kept when a sync sample defines the layer again - and what it composes is
// what a whole-layer decoder does, sample for sample. (A recording's
// full-screen layer with one small figure on it was 8.3 MB a copy on the P1
// Nano VRX, two copies at each sync: its playback ran out of memory.)
void crop_test() {
    constexpr int W = 200, H = 100;
    struct Rect { int x, y, w, h; uint32_t colour; };
    auto sample = [](bool sync, bool define, const std::vector<Rect>& rects) {
        std::vector<uint8_t> b{1, uint8_t(sync ? 1 : 0), 0, 0};
        auto u16 = [&](unsigned v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); };
        unsigned count = 0;
        if (define) { ++count; b.push_back(7); b.push_back(1); b.push_back(3); b.push_back(0); u16(W); u16(H); u16(0); u16(0); }
        if (!rects.empty()) {
            ++count; b.push_back(7); b.push_back(2); u16(unsigned(rects.size()));
            for (const auto& r : rects) {
                std::vector<uint32_t> px(size_t(r.w) * r.h, r.colour);
                uLongf len = compressBound(uLong(px.size() * 4));
                std::vector<uint8_t> z(len);
                compress(z.data(), &len, reinterpret_cast<const Bytef*>(px.data()), uLong(px.size() * 4));
                u16(unsigned(r.x)); u16(unsigned(r.y)); u16(unsigned(r.w)); u16(unsigned(r.h));
                for (int i = 0; i < 4; ++i) b.push_back(uint8_t(len >> (8 * i)));
                b.insert(b.end(), z.begin(), z.begin() + len);
            }
        }
        b[2] = uint8_t(count);
        return b;
    };
    overlay::Decoder whole, crop(true, true);
    crop.keep_retired(true);
    std::vector<uint32_t> a(size_t(W) * H), c(size_t(W) * H);
    auto step = [&](const std::vector<uint8_t>& b, const char* what) {
        check(whole.apply(b.data(), b.size()) && crop.apply(b.data(), b.size()), std::string("crop test: ") + what + ": " + whole.error() + crop.error());
        whole.compose(a.data(), W, H);
        crop.compose(c.data(), W, H);
        check(a == c, std::string("crop test: ") + what + ": the cropped layer composes differently");
    };
    const auto& l = crop.layers()[7];
    step(sample(true, true, {{50, 40, 20, 10, 0xff102030u}}), "first sync");
    check(l.pixels.size() == 200 && l.bx == 50 && l.by == 40 && l.bw == 20 && l.bh == 10, "crop test: the layer is not the box drawn on");
    const uint32_t* held = l.pixels.data();
    (void)crop.take_retired();
    step(sample(true, true, {{50, 40, 20, 10, 0xff405060u}}), "the same sync again");
    check(l.pixels.data() == held && crop.take_retired().empty(), "crop test: a sync sample made a second buffer of the layer");
    step(sample(false, false, {{150, 90, 30, 30, 0}}), "a transparent rectangle elsewhere");
    check(l.pixels.data() == held, "crop test: a transparent rectangle grew the layer");
    step(sample(false, false, {{10, 10, 5, 5, 0x80ffffffu}, {190, 95, 30, 30, 0xff00ff00u}}), "rectangles outside the box, one over the edge");
    check(l.bx == 10 && l.by == 10 && l.bw == 190 && l.bh == 90, "crop test: the box did not grow to what was drawn");
    step(sample(true, true, {{60, 45, 4, 4, 0xffff0000u}}), "a sync with less on it");
    step(sample(true, true, {}), "a sync with nothing on it");
    check(l.pixels.empty(), "crop test: an empty layer kept its pixels");
    step(sample(false, false, {{0, 0, W, H, 0x40000080u}}), "the whole layer");
    step(sample(true, true, {{0, 0, W, 50, 0xff808080u}}), "a sync of its top half");
}
// The encoder alone, behind a slow writer: frames are dropped, and every
// sample written still leaves the reader exactly as the frame it is from
// (after a drop the next one written is a sync sample).
void drop_test() {
    constexpr int n = 64, frames = 300;
    std::vector<std::vector<uint32_t>> truth(frames);
    struct Slow final : overlay::Sink {
        overlay::Decoder decoder;
        std::vector<std::vector<uint32_t>>* truth = nullptr;
        size_t written = 0, after_drop_sync = 0;
        std::string error;
        void sample(const uint8_t* b, size_t size, uint64_t t, bool) override {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            if (!decoder.apply(b, size)) error = decoder.error();
            if (decoder.layers()[1].pixels != (*truth)[t / 1000]) error = "reader differs at frame " + std::to_string(t / 1000);
            ++written;
        }
    } sink;
    sink.truth = &truth;
    overlay::Encoder::Options o;
    o.queue_bytes = 40000; o.sync_interval_us = 100000;
    overlay::Encoder e(sink, o);
    e.start(0);
    std::vector<uint32_t> layer(size_t(n) * n, 0);
    for (int i = 0; i < frames; ++i) {
        // A strip of 4 rows changes; a sync sample gives the layer whole.
        const int row = i % (n / 4) * 4;
        std::fill(layer.begin() + row * n, layer.begin() + (row + 4) * n, 0xff000000u | uint32_t(i));
        truth[i] = layer;
        if (e.begin(uint64_t(i) * 1000)) {
            e.define(1, 0, 0, 0, n, n);
            e.image(1, 0, 0, n, n, layer.data(), n);
        } else e.image(1, 0, row, n, 4, layer.data() + row * n, n);
        e.end();
        if (i % 10 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    e.finish(frames * 1000);
    const auto st = e.stats();
    check(sink.error.empty(), "drop test: " + sink.error);
    check(st.dropped > 0 && st.drops > 0, "drop test: nothing dropped");
    check(st.samples + st.dropped == frames, "drop test: frames lost track of");
    std::printf("  drop test: %llu written, %llu dropped in %llu drops, %llu syncs; the reader right at every one written\n",
                (unsigned long long)st.samples, (unsigned long long)st.dropped, (unsigned long long)st.drops,
                (unsigned long long)st.syncs);
}
} // namespace

int main(int argc, char** argv) {
    try {
        check(argc >= 2, "Usage: lvgl_overlay_test ASSETS [--fixture DIR] [--flight VIDEO] [--level N] [--strategy N] [--threaded 0|1] [--compare-every N]");
        std::string fixture, flight;
        overlay::Encoder::Options options;
        int compare_every = 1;
        for (int i = 2; i + 1 < argc; i += 2) {
            const std::string k = argv[i], v = argv[i + 1];
            if (k == "--fixture") fixture = v;
            else if (k == "--flight") flight = v;
            else if (k == "--level") options.level = std::stoi(v);
            else if (k == "--strategy") options.strategy = std::stoi(v);
            else if (k == "--sync-level") options.sync_level = std::stoi(v);
            else if (k == "--threaded") options.threaded = v != "0";
            else if (k == "--compare-every") compare_every = std::stoi(v);
            else throw std::runtime_error("unknown option " + k);
        }
        if (flight.empty()) drop_test();
        crop_test();
        const int w = 1920, h = 1080;
        lv_init();
        Display display(w, h, "");
        Model model;
        Controller controller(model);
        InlineHud hud(w, h, argv[1]);
        View view(controller, w, h, argv[1], &hud);
        Collect sink;
        sink.keep = true;   // the replay check below plays the samples back
        overlay::Encoder encoder(sink, options);
        std::vector<std::pair<uint64_t, overlay::Stats>> marks;
        std::vector<std::pair<uint64_t, uint64_t>> capture;   // t, capture us
        std::vector<uint32_t> composed(size_t(w) * h);
        uint64_t now = 1000000;
        const uint64_t origin = now;
        std::map<std::string, Compare> phase_compare;
        std::map<std::string, size_t> phase_frames;
        auto frame = [&](const std::string& phase, bool compared) {
            controller.tick(now);
            view.update(now);
            lv_tick_inc(16);
            lv_refr_now(display.lv_display());
            encoder.drain();
            capture.push_back({now - origin, view.take_overlay_us()});
            marks.push_back({now - origin, encoder.stats()});
            check(sink.error.empty(), "decoder: " + sink.error);
            static int n = 0;
            if (compared && (n++ % compare_every) == 0) {
                sink.decoder.compose(composed.data(), w, h);
                const auto c = compare(display.pixels(), composed, w, h);
                auto& p = phase_compare[phase];
                ++phase_frames[phase];
                p.differ += c.differ; p.faint += c.faint; p.worst = std::max(p.worst, c.worst);
                if (c.beyond && !p.beyond) {
                    if (const char* dir = std::getenv("OVERLAY_DEBUG")) {
                        std::filesystem::create_directories(dir);
                        write_png(std::string(dir) + "/" + phase + "-screen.png", display.pixels(), w, h);
                        write_png(std::string(dir) + "/" + phase + "-track.png", composed, w, h);
                    }
                    p.x = c.x; p.y = c.y; p.screen = c.screen; p.track = c.track;
                    for (int id = 0; id < 12; ++id) {
                        const auto& l = sink.decoder.layers()[id];
                        if (l.defined) std::fprintf(stderr, "  layer %d at %d,%d+%d,%d %dx%d z %d visible %d opa %d samples %zu\n", id, l.x, l.y, l.dx, l.dy, l.w, l.h, l.z, l.visible, l.opa, sink.index.size());
                        if (!l.defined || c.x < l.x + l.dx || c.y < l.y + l.dy || c.x >= l.x + l.dx + l.w || c.y >= l.y + l.dy + l.h) continue;
                        std::fprintf(stderr, "  at %d,%d (t %llu) layer %d z %d visible %d opa %d tint %02x%02x%02x pixel %08x\n", c.x, c.y,
                                     (unsigned long long)(now - origin), id, l.z, l.visible, l.opa, l.r, l.g, l.b,
                                     l.pixels[size_t(c.y - l.y - l.dy) * l.w + (c.x - l.x - l.dx)]);
                    }
                }
                p.beyond += c.beyond;
            }
        };
#ifdef KESTREL_OVERLAY_FLIGHT
        if (!flight.empty()) {
            dvr::TelemetryReader telemetry(flight);
            check(telemetry.available(), "no telemetry for " + flight + ": " + telemetry.error());
            model.show_hud = true; model.bf_osd = true; model.dynamic = 2; model.clock = 4; model.link_edge_warning = true;
            model.scene = SceneMode::GalleryPlayback;
            model.playback_controls_visible = false;
            model.backend.media.playing = true;
            model.backend.playback_busy = true;
            HudCache cache;
            encoder.start(origin);
            view.set_overlay(&encoder);
            uint64_t us = 0, last_sample = 0;
            int warn_frames = 0;
            for (;; us += 16667, now += 16667) {
                auto s = telemetry.at(us);
                check(telemetry.error().empty(), "telemetry: " + telemetry.error());
                if (s) last_sample = s->us;
                if (us > last_sample + 1000000) break;
                hud_sample(model, cache, s, us);
                warn_frames += model.backend.playback_warning > 0;
                frame("flight", true);
            }
            encoder.finish(now);
            report("SteadyDigital flight replay (" + std::to_string(us / 1000000) + " s, warning frames " + std::to_string(warn_frames) + ")",
                   sink.index, marks, {{"flight", 0, us}}, hud.layout(), capture);
            for (const auto& [name, c] : phase_compare)
                std::printf("  compare %s: %zu frames, %zu px differ (worst %d): %zu visible, %zu both alpha <= 2%s\n", name.c_str(),
                            phase_frames[name], c.differ, c.worst, c.beyond, c.faint, c.beyond ? (" - first at " + std::to_string(c.x) + "," + std::to_string(c.y)).c_str() : "");
            const auto st = encoder.stats();
            std::printf("  total %llu B in %llu samples (%llu sync), dropped %llu frames in %llu drops, queue peak %zu KB\n",
                        (unsigned long long)st.bytes, (unsigned long long)st.samples, (unsigned long long)st.syncs,
                        (unsigned long long)st.dropped, (unsigned long long)st.drops, st.queue_peak / 1024);
            if (!fixture.empty()) {   // the flight's own track, on its video's timeline (rec_unified_test remux --overlay)
                std::filesystem::create_directories(fixture);
                std::ofstream bin(fixture + "/samples.bin", std::ios::binary);
                bin.write(reinterpret_cast<const char*>(sink.bytes.data()), std::streamsize(sink.bytes.size()));
                std::ofstream json(fixture + "/index.json");
                json << "{\"format\":\"fpvos.overlay-fixture\",\"mime\":\"" << overlay::kMime << "\",\"width\":" << w << ",\"height\":" << h
                     << ",\"timescale\":\"microseconds\",\"duration_us\":" << us << ",\"source\":\"" << flight << "\",\n \"samples\":[\n";
                for (size_t i = 0; i < sink.index.size(); ++i) {
                    const auto& e = sink.index[i];
                    json << (i ? ",\n" : "") << "  {\"t_us\":" << e.t << ",\"offset\":" << e.offset << ",\"size\":" << e.size << ",\"sync\":" << (e.sync ? "true" : "false") << "}";
                }
                json << "\n]}\n";
                std::printf("  fixture: %s (%zu samples, %zu B)\n", fixture.c_str(), sink.index.size(), sink.bytes.size());
            }
            return 0;
        }
#else
        check(flight.empty(), "--flight needs the AR9311 build (dvr/telemetry_track)");
#endif
        // ---- the scripted sequence, 60 frames a second -------------------
        model.show_hud = true; model.clock = 4; model.dynamic = 0; model.bf_osd = false; model.link_edge_warning = true;
        auto& t = model.backend.vrx;
        auto& f = model.backend.flight;
        int step = 0;
        auto telemetry = [&](bool link, int mcs) {
            // As often as they change live: the radio's status twice a
            // second, the flight controller's readings ten times.
            t.stamp_us = now; t.connected = link; t.mcs = mcs; t.frequency_raw = 5800;
            t.voltage_mv = 12000 + step / 30 % 50 * 10; t.cpu_temperature_x100 = 4500 + step / 30 % 30;
            if (link && step % 6 == 0) {
                f.stamp_us = now;
                f.have_cell_v = f.have_amps = f.have_speed = f.have_lq = f.have_timer = f.have_mode = true;
                f.cell_v = 4.1f - (step / 6 % 120) * 0.002f; f.amps = 8 + step / 6 % 7; f.speed_kmh = 40 + step / 6 % 30;
                f.lq_pct = 99; f.arm = true; f.timer_s = step / 60;
                std::snprintf(f.mode, sizeof(f.mode), "ACRO");
                ++model.backend.flight_version;
            }
        };
        const std::vector<Phase> phases = {
            {"canopy idle", 0, 1500000}, {"link up", 1500000, 4000000}, {"red warning", 4000000, 6000000},
            {"warning fades", 6000000, 7000000}, {"dynamic HUD", 7000000, 9000000}, {"betaflight OSD", 9000000, 11000000}};
        encoder.start(origin);
        view.set_overlay(&encoder);
        int max_warning = 0;
        std::vector<std::pair<uint64_t, std::string>> shots;
        for (; now - origin < 11000000; now += 16667, ++step) {
            const uint64_t at = now - origin;
            std::string phase;
            for (const auto& p : phases) if (at >= p.from_us && at < p.to_us) phase = p.name;
            const bool link = at >= 1500000;
            telemetry(link, 7);
            if (link && at < 1500000 + 17000) model.assume_live_video(now);
            // The picture stalls from 3.6 s: red 400 ms later, as live.
            model.backend.media.video_monitored = link;
            if (link && (at < 3600000 || at >= 6000000)) model.backend.media.video_stamp_us = now;
            if (at >= 7000000 && at < 9000000) {
                model.dynamic = 2;
                const float s = float(at - 7000000) / 1e6f;
                model.backend.hud_dx = 0.15f * std::sin(s * 3.1f);
                model.backend.hud_dy = 0.06f * std::sin(s * 4.7f);
            } else if (at >= 9000000) { model.backend.hud_dx = model.backend.hud_dy = 0; }
            if (at >= 9000000 && step % 6 == 0) {   // Betaflight's MSP OSD: ~10 Hz
                model.bf_osd = true; model.backend.serial.stamp_us = now;
                auto& g = model.backend.bf_grid;
                auto text = [&](int row, int col, const std::string& s) { for (char c : s) g[size_t(row) * 53 + col++] = uint16_t(c); };
                g.fill(0);
                char buf[32];
                std::snprintf(buf, sizeof buf, "%.2fV", 16.4 - (step % 200) * 0.01); text(1, 2, buf);
                std::snprintf(buf, sizeof buf, "%02d:%02d", step / 3600, step / 60 % 60); text(1, 45, buf);
                std::snprintf(buf, sizeof buf, "%3dA", 10 + step / 6 % 40); text(17, 3, buf);
                text(18, 21, "ACRO");
                std::snprintf(buf, sizeof buf, "ALT %4dM", 20 + step / 10 % 80); text(17, 40, buf);
            }
            if (at >= 9000000) model.backend.serial.stamp_us = now;
            const int warning = controller.link_warning();
            if (phase == "red warning") max_warning = std::max(max_warning, warning);
            // Compared where only recorded layers are on screen: not while the
            // idle screen shows (or zooms away, the first 2 s after link-up).
            frame(phase, at >= 3500000);
            if (at % 1000000 < 16667 || (phase == "red warning" && at % 250000 < 16667)) shots.push_back({at, phase});
            if (!fixture.empty() && (at % 1000000 < 16667)) {
                sink.decoder.compose(composed.data(), w, h);
                std::filesystem::create_directories(fixture);
                char name[64];
                std::snprintf(name, sizeof name, "/compose-%05llu.png", (unsigned long long)(at / 1000));
                write_png(fixture + name, composed, w, h);
            }
        }
        encoder.finish(now);
        report("scripted sequence", sink.index, marks, phases, hud.layout(), capture);
        std::printf("  layout:");
        for (const auto& r : hud.layout().regions)
            std::printf(" [%u %u %ux%u role %u]", r.x, r.y, r.width, r.height, unsigned(r.role));
        std::printf("\n  red warning phase: link_warning reached %d\n", max_warning);
        const auto st = encoder.stats();
        std::printf("  total %llu B in %llu samples (%llu sync) of %llu frames, dropped %llu frames in %llu drops, queue peak %zu KB\n",
                    (unsigned long long)st.bytes, (unsigned long long)st.samples, (unsigned long long)st.syncs,
                    (unsigned long long)st.frames, (unsigned long long)st.dropped, (unsigned long long)st.drops, st.queue_peak / 1024);
        bool ok = true;
        for (const auto& p : phases) {
            if (!phase_frames.count(p.name)) continue;
            const auto& c = phase_compare[p.name];
            std::printf("  compare %-16s %4zu frames: %8zu px differ (worst %d per channel): %zu visible, %zu both alpha <= 2",
                        p.name.c_str(), phase_frames[p.name], c.differ, c.worst, c.beyond, c.faint);
            if (c.beyond) std::printf(" - first at %d,%d screen %08x track %08x", c.x, c.y, c.screen, c.track);
            std::printf("\n");
            ok &= c.beyond == 0;
        }
        if (!fixture.empty()) {
            std::ofstream bin(fixture + "/samples.bin", std::ios::binary);
            bin.write(reinterpret_cast<const char*>(sink.bytes.data()), std::streamsize(sink.bytes.size()));
            std::ofstream json(fixture + "/index.json");
            json << "{\"format\":\"fpvos.overlay-fixture\",\"mime\":\"" << overlay::kMime << "\",\"width\":" << w << ",\"height\":" << h
                 << ",\"timescale\":\"microseconds\",\"duration_us\":" << (now - origin) << ",\n \"phases\":[";
            for (size_t i = 0; i < phases.size(); ++i)
                json << (i ? "," : "") << "{\"name\":\"" << phases[i].name << "\",\"from_us\":" << phases[i].from_us << ",\"to_us\":" << phases[i].to_us << "}";
            json << "],\n \"compositions\":\"compose-<ms>.png: the reference decoder's composition at that time, every second\",\n \"samples\":[\n";
            for (size_t i = 0; i < sink.index.size(); ++i) {
                const auto& e = sink.index[i];
                json << (i ? ",\n" : "") << "  {\"t_us\":" << e.t << ",\"offset\":" << e.offset << ",\"size\":" << e.size << ",\"sync\":" << (e.sync ? "true" : "false") << "}";
            }
            json << "\n]}\n";
            std::printf("  fixture: %s (%zu samples, %zu B)\n", fixture.c_str(), sink.index.size(), sink.bytes.size());
        }
        if (const char* dump = std::getenv("OVERLAY_DUMP")) {
            // Each layer's image as the track ends (raw ARGB, w x h in the name).
            std::filesystem::create_directories(dump);
            for (int id = 0; id < 12; ++id) {
                const auto& l = sink.decoder.layers()[id];
                if (!l.defined) continue;
                std::ofstream raw(std::string(dump) + "/layer" + std::to_string(id) + "-" + std::to_string(l.w) + "x" + std::to_string(l.h) + ".raw", std::ios::binary);
                raw.write(reinterpret_cast<const char*>(l.pixels.data()), std::streamsize(l.pixels.size() * 4));
            }
        }
        // Played back (ui_lvgl/view_replay_overlay.cpp): the samples through
        // overlay::Player, its layers drawn by the View in GalleryPlayback,
        // against the reference decoder's composition, every frame.
        {
            view.set_overlay(nullptr);
            overlay::Player player;
            overlay::Decoder ref;
            view.set_replay_overlay(&player);
            model.scene = SceneMode::GalleryPlayback;
            model.playback_hud_enabled = true; model.playback_controls_visible = false;
            model.backend.playback_overlay = true; model.backend.playback_hud.reset();
            model.backend.media.playing = true; model.backend.playback_busy = true;
            model.backend.serial.stamp_us = 0;
            size_t next = 0, frames = 0;
            Compare replay;
            bool shot = false;
            for (uint64_t t = 0; next < sink.index.size() || t <= sink.index.back().t + 50000; t += 16667) {
                while (next < sink.index.size() && sink.index[next].t <= t) {
                    const auto& e = sink.index[next++];
                    std::vector<uint8_t> b(sink.bytes.begin() + long(e.offset), sink.bytes.begin() + long(e.offset + e.size));
                    check(ref.apply(b.data(), b.size()), "reference: " + ref.error());
                    player.push(std::move(b));
                }
                player.drain();
                now += 16667;
                model.backend.playback_position_us = t;
                controller.tick(now);
                view.update(now);
                lv_tick_inc(16);
                lv_refr_now(display.lv_display());
                ref.compose(composed.data(), w, h);
                const auto c = compare(display.pixels(), composed, w, h);
                replay.differ += c.differ; replay.faint += c.faint; replay.worst = std::max(replay.worst, c.worst);
                if (c.beyond && !replay.beyond) { replay.x = c.x; replay.y = c.y; replay.screen = c.screen; replay.track = c.track; }
                replay.beyond += c.beyond;
                if (c.beyond && !shot) {
                    shot = true;
                    if (const char* dir = std::getenv("OVERLAY_DEBUG")) {
                        std::filesystem::create_directories(dir);
                        write_png(std::string(dir) + "/replay-screen.png", display.pixels(), w, h);
                        write_png(std::string(dir) + "/replay-track.png", composed, w, h);
                    }
                }
                ++frames;
            }
            check(player.error().empty(), "player: " + player.error());
            std::printf("  replay (View from overlay::Player) %zu frames: %zu px differ (worst %d): %zu visible, %zu both alpha <= 2",
                        frames, replay.differ, replay.worst, replay.beyond, replay.faint);
            if (replay.beyond) std::printf(" - first at %d,%d screen %08x track %08x", replay.x, replay.y, replay.screen, replay.track);
            std::printf("\n");
            ok &= replay.beyond == 0;
            view.set_replay_overlay(nullptr);
            model.backend.playback_overlay = false;
            model.scene = SceneMode::Live;
        }
        check(max_warning == 2, "the scripted red warning did not happen");
        check(ok, "the overlay track's composition differs from the screen");
        std::puts("overlay: ok");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "overlay test failed: %s\n", e.what());
        return 1;
    }
}
