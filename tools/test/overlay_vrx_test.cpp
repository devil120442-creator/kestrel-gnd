// The recording's HUD overlay track (ui/overlay_track.hpp) as the VRX Pro's
// HUD fills it (hud/osd_overlay.cpp), on this machine's GPU - Mesa's software
// rasteriser where there is none (a container): the AR9311s' scripted
// sequence (tools/test/overlay_test.cpp) on hud_shot's rig, and each frame's
// screen against the track's layers as the reference reader composes them.
//
//   overlay_vrx_test [--fixture DIR] [--compare-every N] [--threaded 0|1]
//                    [--off] [--rec] [--level N] [--sync-level N]
//   overlay_vrx_test --decode DIR      decodes a fixture (either engine's)
//
// --off draws the same sequence with no track (the HUD's cost without it).
// Not a ctest, as hud_shot is not: it needs a GPU (or llvmpipe) and runs in
// real time. What it shows: where the screen and the track differ, by how
// much, in each phase - the screen's frame is premultiplied, the track's
// straight, and the reader's "over" is LVGL's, not the GPU's, so a unit or
// two apart is the rounding; more is a real difference.
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <GLES2/gl2.h>

#include "base/settings.hpp"
#include "base/time_util.h"
#include "display/drm.hpp"
#include "display/settings.hpp"
#include "dvr/dvr.hpp"
#include "hal/wifi_ap.hpp"
#include "hud/osd.hpp"
#include "hud/osd_overlay.hpp"
#include "hud/parts.hpp"
#include "hud/settings.hpp"
#include "motion/imu_stream.hpp"
#include "platform/platform.hpp"
#include "region/zones.hpp"
#include "render/gl_context.hpp"
#include "tools/test/fake_parts.hpp"
#include "ui/overlay_track.hpp"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "third_party/stb/stb_image_write.h"

const char kestrel_gnd_version[]    = "test";
const char kestrel_gnd_build_time[] = "2026-01-01 00:00 UTC";
const char kestrel_gnd_git_hash[]   = "0000000";

namespace {

std::vector<uint8_t> g_screen;   // the last frame, premultiplied RGBA, top row first
int g_w = 0, g_h = 0;
bool g_want = false;

class PbufferLayer final : public display::HudLayer {
public:
    PbufferLayer(int w, int h) : w_(w), h_(h) {}
    ~PbufferLayer() override {
        if (surface_ != EGL_NO_SURFACE) eglDestroySurface(GlContext::instance().display(), surface_);
    }
    bool init() override {
        const EGLint a[] = { EGL_WIDTH, w_, EGL_HEIGHT, h_, EGL_NONE };
        surface_ = eglCreatePbufferSurface(GlContext::instance().display(), GlContext::instance().config(), a);
        return surface_ != EGL_NO_SURFACE;
    }
    void begin() override {
        eglMakeCurrent(GlContext::instance().display(), surface_, surface_, GlContext::instance().context());
    }
    void present(const display::Tile&) override { glFinish(); }
private:
    int w_, h_;
    EGLSurface surface_ = EGL_NO_SURFACE;
};

// The track's samples: applied to the reader as they come (the encoder
// unthreaded, they come in end(): the frame's own), and kept.
struct Sink final : overlay::Sink {
    overlay::Decoder decoder;
    struct Entry { uint64_t t; size_t offset, size; bool sync; };
    std::vector<Entry> index;
    std::vector<uint8_t> bytes;
    bool bad = false;
    void sample(const uint8_t* b, size_t n, uint64_t t_us, bool sync) override {
        index.push_back({t_us, bytes.size(), n, sync});
        bytes.insert(bytes.end(), b, b + n);
        if (!decoder.apply(b, n)) { fprintf(stderr, "decode: %s\n", decoder.error().c_str()); bad = true; }
    }
};

using namespace fake_parts;

struct Phase { const char* name; int from_ms, to_ms; };
const Phase kPhases[] = {
    {"canopy idle", 0, 1500}, {"link up", 1500, 4000}, {"red warning", 4000, 6000},
    {"warning fades", 6000, 7000}, {"dynamic HUD", 7000, 9000}, {"betaflight OSD", 9000, 11000},
};
constexpr int kEndMs = 11000;

struct Cmp {
    uint64_t frames = 0, px_close = 0, px_off = 0;   // pixels 3-8 apart, more than 8
    uint64_t worst_off = 0;
    int max_d = 0;
    uint64_t capture_us = 0, frame_us = 0, frames_drawn = 0;
    int worst_ms = -1;
    int bx0 = 1 << 30, by0 = 1 << 30, bx1 = -1, by1 = -1;   // where the worst frame's are
};

// The decoder's straight ARGB, premultiplied as the GPU's frame is, PNG'd
// over black (as hud_shot's are) for a look.
void write_png(const std::string& path, const uint8_t* rgba_premul, int w, int h) {
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for (size_t i = 0; i < (size_t)w * h; i++)
        for (int c = 0; c < 3; c++) rgb[i * 3 + c] = rgba_premul[i * 4 + c];
    stbi_write_png(path.c_str(), w, h, 3, rgb.data(), w * 3);
}
void premultiply(const std::vector<uint32_t>& argb, std::vector<uint8_t>& out) {
    out.resize(argb.size() * 4);
    for (size_t i = 0; i < argb.size(); i++) {
        const uint32_t p = argb[i];
        const unsigned a = p >> 24;
        out[i * 4 + 0] = (uint8_t)((((p >> 16) & 255) * a + 127) / 255);
        out[i * 4 + 1] = (uint8_t)((((p >> 8) & 255) * a + 127) / 255);
        out[i * 4 + 2] = (uint8_t)(((p & 255) * a + 127) / 255);
        out[i * 4 + 3] = (uint8_t)a;
    }
}

int decode_fixture(const std::string& dir) {
    std::ifstream bin(dir + "/samples.bin", std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(bin)), std::istreambuf_iterator<char>());
    std::ifstream js(dir + "/index.json");
    std::stringstream ss;
    ss << js.rdbuf();
    const std::string j = ss.str();
    overlay::Decoder d;
    size_t pos = 0, n = 0, syncs = 0;
    int w = 1920, h = 1080;
    if (size_t p = j.find("\"width\":"); p != std::string::npos) w = atoi(j.c_str() + p + 8);
    if (size_t p = j.find("\"height\":"); p != std::string::npos) h = atoi(j.c_str() + p + 9);
    std::vector<uint32_t> out((size_t)w * h);
    uint64_t lit = 0;
    while ((pos = j.find("\"offset\":", pos)) != std::string::npos) {
        const size_t off = strtoull(j.c_str() + pos + 9, nullptr, 10);
        const size_t sp = j.find("\"size\":", pos);
        const size_t size = strtoull(j.c_str() + sp + 7, nullptr, 10);
        if (j.compare(j.find("\"sync\":", pos) + 7, 4, "true") == 0) syncs++;
        pos = sp;
        if (off + size > bytes.size() || !d.apply(bytes.data() + off, size)) {
            printf("%s: sample %zu does not decode: %s\n", dir.c_str(), n, d.error().c_str());
            return 1;
        }
        n++;
    }
    d.compose(out.data(), w, h);
    for (uint32_t p : out) lit += (p >> 24) != 0;
    printf("%s: %zu samples (%zu sync), %zu B, all decode; layers:", dir.c_str(), n, syncs, bytes.size());
    for (int id = 0; id < 256; id++) {
        const auto& l = d.layers()[id];
        if (l.defined) printf(" %d(%dx%d%s)", id, l.w, l.h, l.visible ? "" : " hidden");
    }
    printf("; the last frame composed: %llu pixels drawn\n", (unsigned long long)lit);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    setenv("KESTREL_SIM_REFRESH_SYNC", "1", 1);
    std::string fixture;
    int compare_every = 2;
    bool off = false, rec = false;
    overlay::Encoder::Options opt;
    opt.threaded = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--decode") return decode_fixture(next());
        else if (a == "--fixture") fixture = next();
        else if (a == "--compare-every") compare_every = std::max(0, atoi(next()));
        else if (a == "--threaded") opt.threaded = atoi(next()) != 0;
        else if (a == "--off") off = true;
        else if (a == "--rec") rec = true;
        else if (a == "--level") opt.level = atoi(next());
        else if (a == "--sync-level") opt.sync_level = atoi(next());
        else { fprintf(stderr, "unknown %s\n", a.c_str()); return 2; }
    }
    // REC on, as while recording: the recorder says so to the HUD (REC) and the
    // inbox does (the HUD hands the recording its readings each frame). A frame
    // that does not end in 10 s is a HUD thread that has locked itself up (it
    // did, in frame_timers, on the first frame of every recording).
    std::atomic<int> frames_done{0};
    if (rec) {
        DvrRecorder::instance().test_force_recording(true);
        DvrRecorder::instance().inbox().set_recording(true);
        std::thread([&frames_done] {
            int seen = -1;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(10));
                if (frames_done == seen) {
                    fprintf(stderr, "FAIL: no frame in 10 s with REC on (the HUD thread is stuck)\n");
                    _exit(3);
                }
                seen = frames_done;
            }
        }).detach();
    }
    if (opt.threaded) compare_every = 0;   // samples then come later than the frame
    const int W = 1920, H = 1080;

    Settings settings;
    settings.set(hud::setting::clock_show, 4);   // ON, 24 h: the clock in every phase
    settings.set(hud::setting::bg_video_enabled, false);
    settings.set(hud::setting::hud_overlay, 1);
    zones::load(settings);
    auto dev = std::make_shared<DrmDevice>(settings);
    dev->drm_fd = -1;
    dev->output_list = new modeset_output();
    dev->output_list->mode.hdisplay = W;
    dev->output_list->mode.vdisplay = H;
    dev->output_list->mode.vrefresh = 60;
    dev->set_sync_mode(settings.get(display::setting::display_lock("")));
    dev->test_modes = {{W, H, 60}};
    if (!GlContext::instance().init_surfaceless()) { fprintf(stderr, "no surfaceless EGL\n"); return 1; }
    printf("GL: %s\n", (const char*)glGetString(GL_RENDERER));

    FakeCamera camera; FakeEncoder encoder; FakeAirRadio air_radio; FakeUnit unit; FakeFc fc; FakeRadio radio; FakeTiming timing;
    hud::Parts parts{camera, encoder, air_radio, unit, fc, radio, timing};
    std::atomic<bool> stop{false};
    std::unique_ptr<display::HudLayer> layer(new PbufferLayer(W, H));
    OSD osd(parts, settings, dev, platform::make_canvas(), std::move(layer), 1000, &stop, false);
    osd.set_frame_hook([](int w, int h) {
        if (!g_want) return;
        g_w = w; g_h = h;
        std::vector<uint8_t> raw((size_t)w * h * 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
        g_screen.resize(raw.size());
        for (int y = 0; y < h; y++)
            memcpy(&g_screen[(size_t)y * w * 4], &raw[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
    });
    osd.test_init();
    osd.test_set_local(48.0f, 12.1f);
    kestrel_ui::UiPreferences prefs;
    prefs.clock = 4;
    osd.test_take_prefs(prefs);
    {
        const double zero[3] = {0, 0, 0};
        motion::ImuStream::get().test_fix_bias(zero);
    }

    // The flight controller's screen (MSP DisplayPort, as hud_shot's).
    auto fc_screen = [&](const std::vector<std::pair<std::pair<int, int>, std::string>>& lines) {
        std::vector<uint8_t> bytes;
        auto frame = [&](const std::vector<uint8_t>& payload) {
            const uint8_t size = (uint8_t)payload.size(), cmd = 182;
            uint8_t ck = size ^ cmd;
            bytes.insert(bytes.end(), {'$', 'M', '>', size, cmd});
            for (uint8_t b : payload) { bytes.push_back(b); ck ^= b; }
            bytes.push_back(ck);
        };
        frame({2});
        for (const auto& l : lines) {
            std::vector<uint8_t> p = {3, (uint8_t)l.first.first, (uint8_t)l.first.second, 0};
            p.insert(p.end(), l.second.begin(), l.second.end());
            frame(p);
        }
        frame({4});
        for (size_t i = 0; i < bytes.size(); i += air::FcChunk::kMax) {
            air::FcChunk c;
            c.n = (uint16_t)std::min<size_t>(air::FcChunk::kMax, bytes.size() - i);
            memcpy(c.b, &bytes[i], c.n);
            fc.push(c);
        }
    };

    Sink sink;
    overlay::Encoder enc(sink, opt);
    const uint64_t origin = get_time_us();
    if (!off) {
        enc.start(origin);
        // Each frame compared with its screen: each frame's layers redrawn.
        // Not compared: paced as a recording is (hud/osd_overlay.hpp).
        osd.set_overlay_paced(compare_every == 0);
        osd.set_overlay(&enc);
    }

    gnd::RadioState& st = radio.s;
    Cmp cmp[6];
    std::vector<uint32_t> composed((size_t)W * H);
    std::vector<uint8_t> premul;
    int frame_no = 0, last_tel = -1, last_vrx = -1, last_bf = -1, phase_was = -1;
    bool link = false, dyn = false, bf = false;
    int max_warning = 0;
    const char* dump = getenv("OVERLAY_DUMP");
    for (;;) {
        const uint64_t now = get_time_us();
        const int ms = (int)((now - origin) / 1000);
        if (ms >= kEndMs) break;
        int ph = 0;
        while (ph < 5 && ms >= kPhases[ph + 1].from_ms) ph++;
        if (ph != phase_was) { HudOverlay::take_us(osd); phase_was = ph; }
        // The script.
        if (ms >= 1500 && !link) {
            link = true;
            st.link.state = gnd::kLinkUp; st.link.active = true;
            st.link.snr = 24.5f; st.link.mcs = st.link.rx_mcs_val = 8;
            st.link.tx_freq = st.link.rx_freq = 5800; st.link.bw_step = 4; st.link.air_pwr_mw = 25;
            st.video_mbps = 18.0f; st.dist_m = 42;
            unit.s.info.version = unit.s.info.kestrel = true;
            unit.s.vtx_temp_valid = true; unit.s.vtx_cpu_c = 55.0f;
            st.rf_caps = gnd::RF_CAP_POWER | gnd::RF_CAP_MCS | gnd::RF_CAP_BW | gnd::RF_CAP_CHAN;
            st.max_bw_mhz = 40;
            osd.set_video_resolution(1920, 1080);
            osd.test_set_framerate(60);
            unit.publish();
        }
        if (link) { st.link.last_update_ms = kestrel_ui::monotonic_us() / 1000; radio.publish(); }
        // Flight values at 10 Hz, the receiver's at 2 Hz (as the AR9311s' test).
        if (link && ms / 100 != last_tel) {
            last_tel = ms / 100;
            BfTelem t;
            t.arm = 1;
            t.have_timer = true; t.timer_s = ms / 1000;
            t.have_cell_v = true; t.cell_v = 4.10f - 0.0007f * (ms / 100);
            t.have_amps = true; t.amps = 12.0f + 6.0f * sinf(ms / 700.0f);
            osd.test_set_telem(&t);
            st.dist_m = 42 + ms / 100;
            radio.publish();
        }
        if (ms / 500 != last_vrx) { last_vrx = ms / 500; osd.test_set_local(48.0f + (last_vrx % 3), 12.1f - 0.01f * last_vrx); }
        // The link at its weakest 4.8-6 s (MCS 0 on 5 MHz: two blocks of range
        // left, red), then strong again (the glow fades). Not the AR9311s'
        // stalled picture: a picture gone puts the idle title up here, which
        // is not recorded. Not from 4 s: the warning waits 3 s from the first
        // picture (1.5 s), then for a reading of the range as fine
        // (kestrel_ui::LinkWarning).
        const bool weak = link && ms >= 4800 && ms < 6000;
        if (link && (st.link.rx_mcs_val == 2) != weak) {
            st.link.rx_mcs_val = st.link.mcs = weak ? 2 : 8;   // 2: MCS 0 (ar_mcs_label)
            st.link.bw_step = weak ? 2 : 4;
            radio.publish();
        }
        const bool video = link;
        if (video && frame_no % 60 == 0) {
            // The radio's rate and the renderer's statistics, each second (hud_shot's video()).
            radio.rate(st.video_mbps);
            latency_stats ls{};
            ls.proc_latency.avg = 4.0f; ls.tx_latency.avg = 9.0f; ls.decoding_latency.avg = 5.0f; ls.display_latency.avg = 8.0f;
            ls.total_latency.avg = ls.total_latency.max = 26.0f;
            osd.update_stats(60, ls);
            timing.s.air_delay_ms = 13.0f; timing.s.air_delay_valid = true;
            timing.publish();
        }
        if (video) {
            osd.notify_video_frame(frame_no % 30 == 0);
            LatencyFrame lf{};
            lf.processing_ms = 4.0f; lf.net_ms = 9.0f; lf.dec_ms = 5.0f; lf.disp_ms = 8.0f;
            lf.pace_ms = 16.7f; lf.video_mbps = 18.0f; lf.rf_mbps = 24.0f;
            osd.add_latency_frame(lf);
        }
        // Dynamic HUD 7-9 s, the camera turning.
        const bool want_dyn = ms >= 7000 && ms < 9000;
        const bool want_bf = ms >= 9000;
        if (want_dyn != dyn || want_bf != bf) {
            dyn = want_dyn; bf = want_bf;
            prefs.dynamic = dyn ? 2 : 0;
            prefs.bf_osd = bf;
            osd.test_take_prefs(prefs);
        }
        if (dyn) {
            air::ImuBatch b;
            b.message = true;
            b.rx_ms = (int64_t)(kestrel_ui::monotonic_us() / 1000);
            b.t0_us = get_time_us();
            b.gyro_lsb = 16.4; b.accel_lsb = 2048;
            b.n = 16;
            const float s = (ms - 7000) / 1000.0f;
            for (int i = 0; i < b.n; i++) {
                b.s[i].dt_us = (uint16_t)(i * 1000);
                b.s[i].gyro[0] = (int16_t)(16.4f * 150.0f * sinf(s * 3.0f));
                b.s[i].gyro[1] = (int16_t)(16.4f * 120.0f * sinf(s * 2.1f + 1.0f));
                b.s[i].gyro[2] = (int16_t)(16.4f * 200.0f * sinf(s * 2.6f + 2.0f));
                b.s[i].accel[0] = 0; b.s[i].accel[1] = 0; b.s[i].accel[2] = 2048;
            }
            motion::ImuStream::get().add(b);
        }
        if (bf && ms / 100 != last_bf) {
            last_bf = ms / 100;
            char tm[16], v[16], a[16];
            snprintf(tm, sizeof(tm), "%02d:%02d", ms / 60000, (ms / 1000) % 60);
            snprintf(v, sizeof(v), "%.1fV", 16.4f - 0.01f * (ms / 100 % 50));
            snprintf(a, sizeof(a), "%.1fA", 12.0f + 0.3f * (ms / 100 % 17));
            fc_screen({{{1, 2}, "ACRO"}, {{1, 45}, v}, {{18, 2}, tm}, {{18, 44}, a}, {{9, 22}, (ms / 500) % 2 ? "LAND NOW" : "        "}});
        }

        const bool compare = !off && compare_every && ms >= 3500 && frame_no % compare_every == 0;
        g_want = compare;
        const auto f0 = std::chrono::steady_clock::now();
        osd.test_frame();
        const auto f1 = std::chrono::steady_clock::now();
        g_want = false;
        Cmp& c = cmp[ph];
        {
            const auto& e = sink.decoder.layers()[8];
            if (e.defined && e.visible && e.opa > 2) max_warning = std::max(max_warning, e.g < 128 ? 2 : 1);
        }
        c.frame_us += (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(f1 - f0).count();
        c.frames_drawn++;
        if (!off) c.capture_us += HudOverlay::take_us(osd);
        if (compare && g_w == W && g_h == H) {
            sink.decoder.compose(composed.data(), W, H);
            premultiply(composed, premul);
            uint64_t n_off = 0;
            int bx0 = 1 << 30, by0 = 1 << 30, bx1 = -1, by1 = -1;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    const size_t i = ((size_t)y * W + x) * 4;
                    int d = 0;
                    for (int k = 0; k < 4; k++) d = std::max(d, abs((int)premul[i + k] - (int)g_screen[i + k]));
                    c.max_d = std::max(c.max_d, d);
                    if (d > 8) {
                        n_off++;
                        bx0 = std::min(bx0, x); bx1 = std::max(bx1, x); by0 = std::min(by0, y); by1 = std::max(by1, y);
                    } else if (d > 2) c.px_close++;
                }
            c.frames++;
            c.px_off += n_off;
            if (n_off > c.worst_off || c.worst_ms < 0) {
                c.worst_off = n_off; c.worst_ms = ms;
                c.bx0 = bx0; c.by0 = by0; c.bx1 = bx1; c.by1 = by1;
                if (dump) {
                    std::filesystem::create_directories(dump);
                    char p[512];
                    snprintf(p, sizeof(p), "%s/phase%d-screen.png", dump, ph);
                    write_png(p, g_screen.data(), W, H);
                    snprintf(p, sizeof(p), "%s/phase%d-track.png", dump, ph);
                    write_png(p, premul.data(), W, H);
                }
            }
        }
        frame_no++;
        frames_done = frame_no;
        const auto spent = std::chrono::steady_clock::now() - f0;
        if (spent < std::chrono::milliseconds(16)) std::this_thread::sleep_for(std::chrono::milliseconds(16) - spent);
    }
    const uint64_t end_us = get_time_us();
    osd.set_overlay(nullptr);
    osd.test_frame();   // its textures let go, on the HUD's thread
    if (!off) enc.finish(end_us);

    const overlay::Stats s = enc.stats();
    printf("%s, %d frames in %.1f s\n", off ? "no track (--off)" : "track", frame_no, (end_us - origin) / 1e6);
    printf("%-15s %6s %8s %9s %9s %8s %10s %10s  %s\n", "phase", "frames", "KB/s", "close/fr", "off/fr", "max d",
           "frame ms", "capture ms", "worst frame's differing pixels (> 8)");
    // Bytes by phase, from the samples' times.
    for (int p = 0; p < 6; p++) {
        uint64_t bytes = 0;
        for (const auto& e : sink.index)
            if (e.t >= (uint64_t)kPhases[p].from_ms * 1000 && e.t < (uint64_t)kPhases[p].to_ms * 1000) bytes += e.size;
        const Cmp& c = cmp[p];
        const double secs = (kPhases[p].to_ms - kPhases[p].from_ms) / 1000.0;
        char where[96] = "";
        if (c.worst_off) snprintf(where, sizeof(where), "%llu at %d ms, x %d-%d y %d-%d", (unsigned long long)c.worst_off,
                                  c.worst_ms, c.bx0, c.bx1, c.by0, c.by1);
        printf("%-15s %6llu %8.1f %9.0f %9.0f %8d %10.2f %10.2f  %s\n", kPhases[p].name, (unsigned long long)c.frames,
               bytes / 1024.0 / secs, c.frames ? (double)c.px_close / c.frames : 0.0, c.frames ? (double)c.px_off / c.frames : 0.0,
               c.max_d, c.frames_drawn ? c.frame_us / 1000.0 / c.frames_drawn : 0.0,
               c.frames_drawn ? c.capture_us / 1000.0 / c.frames_drawn : 0.0, where);
    }
    if (!off) {
        printf("warning seen in the track: %s\n", max_warning == 2 ? "red" : max_warning == 1 ? "amber only" : "none");
        printf("samples %llu (sync %llu), %.1f KB, %.1f KB/s; dropped %llu; deflate %.1f ms/s; queue peak %.2f MB; raw %.1f MB\n",
               (unsigned long long)s.samples, (unsigned long long)s.syncs, s.bytes / 1024.0, s.bytes / 1024.0 / (kEndMs / 1000.0),
               (unsigned long long)s.dropped, s.deflate_us / 1000.0 / (kEndMs / 1000.0), s.queue_peak / 1048576.0, s.raw_bytes / 1048576.0);
        printf("per layer KB/s:");
        for (int id = 0; id < 12; id++)
            if (s.layer_bytes[id]) printf(" %d %.1f", id, s.layer_bytes[id] / 1024.0 / (kEndMs / 1000.0));
        printf("\n");
    }
    if (!fixture.empty() && !off) {
        std::filesystem::create_directories(fixture);
        std::ofstream bin(fixture + "/samples.bin", std::ios::binary);
        bin.write(reinterpret_cast<const char*>(sink.bytes.data()), std::streamsize(sink.bytes.size()));
        std::ofstream json(fixture + "/index.json");
        json << "{\"format\":\"fpvos.overlay-fixture\",\"engine\":\"vrx-pro\",\"mime\":\"" << overlay::kMime << "\",\"width\":" << W
             << ",\"height\":" << H << ",\"timescale\":\"microseconds\",\"duration_us\":" << (end_us - origin) << ",\n \"phases\":[";
        for (int p = 0; p < 6; p++)
            json << (p ? "," : "") << "{\"name\":\"" << kPhases[p].name << "\",\"from_us\":" << kPhases[p].from_ms * 1000
                 << ",\"to_us\":" << kPhases[p].to_ms * 1000 << "}";
        json << "],\n \"samples\":[\n";
        for (size_t i = 0; i < sink.index.size(); i++) {
            const auto& e = sink.index[i];
            json << (i ? ",\n" : "") << "  {\"t_us\":" << e.t << ",\"offset\":" << e.offset << ",\"size\":" << e.size
                 << ",\"sync\":" << (e.sync ? "true" : "false") << "}";
        }
        json << "\n]}\n";
        // The last frame as the reader composes it.
        sink.decoder.compose(composed.data(), W, H);
        premultiply(composed, premul);
        write_png(fixture + "/compose-end.png", premul.data(), W, H);
        printf("fixture: %s (%zu samples, %zu B)\n", fixture.c_str(), sink.index.size(), sink.bytes.size());
    }
    stop = true;
    return sink.bad ? 1 : 0;
}
