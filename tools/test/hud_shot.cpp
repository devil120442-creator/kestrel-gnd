// The HUD's screens drawn off the goggle: an OSD on a PC's GPU (a render
// node, no display), given parts of its own (a link, an air unit) and a
// picture, keys
// pressed as the buttons would, and each screen it draws written to OUTDIR as
// a PNG, with a digest of its pixels:
//
//   hud_shot OUTDIR [canopy | arena | arena_full | off | scenes | analog] [render node]
//
// canopy (the default) takes the idle screen, the HUD, every tab of the
// menu and the channel page, and with HUD_SHOT_DVR the gallery; the other
// HUD styles the idle screen and the HUD. Every style ends with the freestyle
// tricks: a trick landed, a combo, the flight's card. analog takes the
// analog receiver's channel page (a search finished, a picture locked) in
// its SPECTRUM view (the default), the cursor on VIEW, then GRID. The render node is
// /dev/dri/renderD128 unless given.
//
// canopy then draws, and scenes draws alone, the UI simulator's scenes
// (ui/sim_scenes.hpp: the same states kestrel-ui-shot draws on the AR9311s'
// LVGL engine), each as sim_<name>.png and sim_<name>.pam - the frame as the
// HUD hands it to the display, premultiplied RGBA with its alpha, which the
// sheet (tools/ui_sim_sheet.cpp, tools/ui_sim.sh) needs: the VRX Pro's live
// screen drops pixels of alpha 0 over the video, its screen recording keeps
// them.
//
// With no render node (a container, a Mac's VM) - or HUD_SHOT_SURFACELESS set
// - it draws on Mesa's software rasteriser instead (llvmpipe, EGL's
// surfaceless platform, the frames in a pbuffer): the same GLES code, close
// to the goggle's pictures but not the same pixels (the rasteriser's own
// rounding and blending). HUD_SHOT_HEIGHT=720 draws a 1280x720 screen in
// place of 1920x1080.
//
// Not a ctest: it needs a GPU, and its pictures are this machine's (its
// fonts, its driver). What it is for is a change to how the HUD is drawn
// that should change nothing: the same digests before and after, on the
// same machine. The animations run on the clock, so each screen is taken
// once they have settled.
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include <cairo.h>
#include <GLES2/gl2.h>

#include "base/settings.hpp"
#include "display/drm.hpp"
#include "display/settings.hpp"
#include "dvr/dvr.hpp"
#include "dvr/dvr_library.hpp"
#include "kestrel_gnd_config.h"
#include "platform/platform.hpp"
#include "radio/ar8030_sky.hpp"
#include "base/time_util.h"
#include "hud/osd.hpp"
#include "hud/parts.hpp"
#include "tools/test/fake_parts.hpp"
#include "motion/tricks.hpp"
#include "hud/settings.hpp"
#include "region/settings.hpp"
#include "region/zones.hpp"
#include "system/gnd/analog_channels.hpp"
#include "render/gl_context.hpp"
#include "hal/wifi_ap.hpp"
#include "ui/sim_scenes.hpp"
#include "ui/clock.hpp"

// The version SYSTEM shows, the same in every build: the stamp's own would
// put a new build time on that tab each build (the library's is not linked
// in with these defined).
const char kestrel_gnd_version[]    = "test";
const char kestrel_gnd_build_time[] = "2026-01-01 00:00 UTC";
const char kestrel_gnd_git_hash[]   = "0000000";

namespace {

std::vector<uint8_t> g_pixels;   // the last frame, RGBA, top row first
int g_w = 0, g_h = 0;
bool g_want = false;

uint64_t fnv(const std::vector<uint8_t>& v) {
    uint64_t h = 1469598103934665603ull;
    for (uint8_t b : v) { h ^= b; h *= 1099511628211ull; }
    return h;
}

// The frame as it is, premultiplied RGBA with its alpha (PAM, as
// kestrel-ui-shot's Display::dump writes, though that one's is straight).
void write_pam(const std::string& path) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) { perror(path.c_str()); return; }
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", g_w, g_h);
    fwrite(g_pixels.data(), 1, g_pixels.size(), f);
    fclose(f);
}

// The HUD's layer with no display: a pbuffer the size of the screen, on the
// surfaceless EGL display (GlContext::init_surfaceless). Its frames are read
// by the frame hook before present(), and go nowhere.
class PbufferLayer final : public display::HudLayer {
public:
    PbufferLayer(int w, int h) : w_(w), h_(h) {}
    ~PbufferLayer() override {
        if (surface_ != EGL_NO_SURFACE) eglDestroySurface(GlContext::instance().display(), surface_);
    }
    bool init() override {
        const EGLint a[] = { EGL_WIDTH, w_, EGL_HEIGHT, h_, EGL_NONE };
        surface_ = eglCreatePbufferSurface(GlContext::instance().display(), GlContext::instance().config(), a);
        if (surface_ == EGL_NO_SURFACE) { fprintf(stderr, "no pbuffer (0x%x)\n", eglGetError()); return false; }
        return true;
    }
    void begin() override {
        eglMakeCurrent(GlContext::instance().display(), surface_, surface_, GlContext::instance().context());
    }
    void present(const display::Tile&) override { glFinish(); }
private:
    int w_, h_;
    EGLSurface surface_ = EGL_NO_SURFACE;
};

void write_png(const std::string& path) {
    // Over black, as the screen shows it with no picture behind: the frame is
    // premultiplied RGBA, so its colour is what it adds. cairo's RGB24 is
    // BGRx in memory on a little-endian machine.
    const int stride = cairo_format_stride_for_width(CAIRO_FORMAT_RGB24, g_w);
    std::vector<uint8_t> argb((size_t)stride * g_h);
    for (int y = 0; y < g_h; y++)
        for (int x = 0; x < g_w; x++) {
            const uint8_t* p = &g_pixels[((size_t)y * g_w + x) * 4];
            uint8_t* q = &argb[(size_t)y * stride + x * 4];
            q[0] = p[2]; q[1] = p[1]; q[2] = p[0]; q[3] = 255;
        }
    cairo_surface_t* s = cairo_image_surface_create_for_data(argb.data(), CAIRO_FORMAT_RGB24, g_w, g_h, stride);
    cairo_surface_write_to_png(s, path.c_str());
    cairo_surface_destroy(s);
}

using namespace fake_parts;
struct FakeAnalog : Fake<gnd::Analog> {
    void set_analog(bool on) override { s.mode = on ? gnd::ANALOG_ON : gnd::ANALOG_OFF; publish(); }
    void tune(int mhz) override { s.freq_mhz = mhz; publish(); }
    void set_antenna(int mode) override { s.ant_mode = mode; publish(); }
    void set_standard(int mode) override { s.standard = mode; publish(); }
    void set_sharpness(int level) override { s.sharpness = level; publish(); }
    void set_noise_reduction(bool on) override { s.noise_reduction = on; publish(); }
    void set_colour(bool on) override { s.colour = on; publish(); }
    void set_no_signal(int) override {}
    void search() override {}
    void search_cancel() override {}
    void set_option(int id, int value) override { s.opt[id] = value; publish(); }
};

struct Rig {
    FakeCamera camera;
    FakeEncoder encoder;
    FakeAirRadio air_radio;
    FakeUnit unit;
    FakeFc fc;
    FakeRadio radio;
    FakeTiming timing;
    FakeAnalog analog;
    hud::Parts parts{camera, encoder, air_radio, unit, fc, radio, timing};
    gnd::RadioState& st = radio.s;
    air::UnitState& air = unit.s;
    OSD* osd = nullptr;
    std::string out;
    int shots = 0;
    // Each picture's latency (video()): its stages scaled to lat_ms, and
    // strips > 1 timed strip by strip.
    float lat_ms = 26.0f;
    int strips = 0;
    float strip_ms[kLatSlices] = {0, 0, 0, 0};
    bool video_on = true;   // pictures arriving (a scene's link lost: none)

    uint64_t scanned_ms_ = 0;
    void frames(int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            osd->test_frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }
    // Pictures arriving for ms (the renderer's calls), with the HUD drawing.
    void video(int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        int n = 0;
        // The rate the renderer would measure: 60 while pictures arrive.
        osd->test_set_framerate(video_on ? 60 : 0);
        while (std::chrono::steady_clock::now() < end) {
            // The radio's report, fresh each frame (ReceiverControls counts a
            // link 6 s old as gone).
            if (st.link.active) { st.link.last_update_ms = kestrel_ui::monotonic_us() / 1000; radio.publish(); }
            // The radio's channel scan while linked, as the AR9311 sim's
            // (RADIO > Channel opens on one).
            const uint64_t now_ms = kestrel_ui::monotonic_us() / 1000;
            if (st.link.state == gnd::kLinkUp && now_ms - scanned_ms_ >= 500) {
                scanned_ms_ = now_ms;
                radio.scan(sim_scan(now_ms, st.link.tx_freq));
            }
            if (!video_on) { osd->test_frame(); std::this_thread::sleep_for(std::chrono::milliseconds(16)); continue; }
            if (n % 60 == 0) {
                radio.rate(st.video_mbps);   // the radio's, each second
                // The renderer's latency statistics, each second, from the
                // same stages as the pictures' below; and the air's part of
                // it (gnd::Timing), so ARENA shows capture to scan-out, as
                // the AR9311 sim's does.
                const float k = lat_ms / 26.0f;
                latency_stats ls{};
                ls.proc_latency.avg = 4.0f * k; ls.tx_latency.avg = 9.0f * k;
                ls.decoding_latency.avg = 5.0f * k; ls.display_latency.avg = 8.0f * k;
                ls.total_latency.avg = ls.total_latency.max = lat_ms;
                osd->update_stats(60, ls);
                timing.s.air_delay_ms = 13.0f * k; timing.s.air_delay_valid = true;
                timing.publish();
            }
            osd->notify_video_frame(n++ % 30 == 0);
            LatencyFrame lf{};
            const float k = lat_ms / 26.0f;
            lf.processing_ms = 4.0f * k; lf.net_ms = 9.0f * k; lf.dec_ms = 5.0f * k; lf.disp_ms = 8.0f * k;
            lf.pace_ms = 16.7f; lf.video_mbps = 18.0f; lf.rf_mbps = 24.0f;
            if (strips > 1) {
                lf.nslices = (uint8_t)strips;
                for (int i = 0; i < strips && i < kLatSlices; i++) lf.slice_ms[i] = strip_ms[i];
            }
            osd->add_latency_frame(lf);
            osd->test_frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }
    void key(int k, int settle_ms = 400) {
        osd->handle_key(k);
        video(settle_ms);
    }
    void shot(const char* name) {
        video(1200);   // settled
        g_want = true;
        osd->test_frame();
        g_want = false;
        char path[512];
        snprintf(path, sizeof(path), "%s/%02d_%s.png", out.c_str(), shots++, name);
        write_png(path);
        printf("%016llx %s\n", (unsigned long long)fnv(g_pixels), name);
        fflush(stdout);
    }
    // A scene of the simulator's (ui/sim_scenes.hpp): sim_<name>.png and .pam.
    void scene_shot(const char* name, int settle_ms) {
        if (settle_ms > 0) video(settle_ms);
        g_want = true;
        osd->test_frame();
        g_want = false;
        const std::string base = out + "/sim_" + name;
        write_png(base + ".png");
        write_pam(base + ".pam");
        printf("%016llx sim_%s\n", (unsigned long long)fnv(g_pixels), name);
        fflush(stdout);
    }
    void publish() {
        radio.publish();
        unit.publish();
    }
    // The flight controller's screen, as MSP DisplayPort frames (MSP v1,
    // function 182) on the FC channel: strings at rows and columns, then
    // the draw that shows them.
    void fc_screen(const std::vector<std::pair<std::pair<int, int>, std::string>>& lines) {
        std::vector<uint8_t> bytes;
        auto frame = [&](const std::vector<uint8_t>& payload) {
            const uint8_t size = (uint8_t)payload.size(), cmd = 182;
            uint8_t ck = size ^ cmd;
            bytes.insert(bytes.end(), {'$', 'M', '>', size, cmd});
            for (uint8_t b : payload) { bytes.push_back(b); ck ^= b; }
            bytes.push_back(ck);
        };
        frame({2});                                  // clear
        for (const auto& l : lines) {
            std::vector<uint8_t> p = {3, (uint8_t)l.first.first, (uint8_t)l.first.second, 0};
            p.insert(p.end(), l.second.begin(), l.second.end());
            frame(p);
        }
        frame({4});                                  // draw
        for (size_t i = 0; i < bytes.size(); i += air::FcChunk::kMax) {
            air::FcChunk c;
            c.n = (uint16_t)std::min<size_t>(air::FcChunk::kMax, bytes.size() - i);
            memcpy(c.b, &bytes[i], c.n);
            fc.push(c);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    // DISPLAY > Refresh Sync, as the VRX Pro has it (platform/pc.cpp): before
    // anything asks platform::caps().
    setenv("KESTREL_SIM_REFRESH_SYNC", "1", 1);
    if (argc < 2) {
        fprintf(stderr, "usage: %s OUTDIR [canopy|arena|arena_full|off|scenes|analog] [render node]\n", argv[0]);
        return 2;
    }
    const std::string style = argc > 2 ? argv[2] : "canopy";
    const char* node = argc > 3 ? argv[3] : "/dev/dri/renderD128";
    const bool scenes_only = style == "scenes";
    const bool analog = style == "analog";
    const int overlay = style == "off" ? 0 : (style == "canopy" || scenes_only || analog) ? 1 : style == "arena" ? 2 : style == "arena_full" ? 3 : -1;
    if (overlay < 0) { fprintf(stderr, "unknown style %s\n", style.c_str()); return 2; }
    const char* hs = getenv("HUD_SHOT_HEIGHT");
    const int screen_h = hs && atoi(hs) == 720 ? 720 : 1080, screen_w = screen_h == 720 ? 1280 : 1920;
    // The render node, or failing that (or asked) Mesa's software rasteriser.
    const int fd = getenv("HUD_SHOT_SURFACELESS") ? -1 : open(node, O_RDWR | O_CLOEXEC);
    const bool surfaceless = fd < 0;
    if (surfaceless && !getenv("HUD_SHOT_SURFACELESS"))
        fprintf(stderr, "%s: %s - drawing on the software rasteriser (surfaceless EGL)\n", node, strerror(errno));

    // The settings it starts with: what the goggle has by default, but the
    // clock (which would differ between two runs), the background clip and
    // the HUD style asked for.
    // The idle screen's background, from HUD_SHOT_ASSETS (a background.png
    // of the caller's) - none on a PC otherwise.
    if (const char* assets = getenv("HUD_SHOT_ASSETS")) osd_set_assets_dir(assets);
    Settings settings;
    settings.set(hud::setting::clock_show, 0);
    settings.set(hud::setting::bg_video_enabled, false);
    settings.set(hud::setting::hud_overlay, overlay);
    if (analog) settings.set(region::setting::time_zone, std::string("Europe/Paris"));   // rules to hatch
    zones::load(settings);

    // A 1080p screen with nothing behind it: the OSD's frames are drawn into
    // GBM buffers on the render node and never shown.
    auto dev = std::make_shared<DrmDevice>(settings);
    dev->drm_fd = fd;
    dev->output_list = new modeset_output();
    dev->output_list->mode.hdisplay = screen_w;
    dev->output_list->mode.vdisplay = screen_h;
    dev->output_list->mode.vrefresh = 60;
    // What a 1080p60 screen lists (display/drm.hpp's test_modes): Screen
    // Mode, Calibrate Screen and Refresh Sync read it as the VRX Pro's.
    // Refresh Sync as main.cpp starts it (platform/kms_gles.cpp): the saved
    // value, AUTO by default (display/settings.hpp).
    dev->set_sync_mode(settings.get(display::setting::display_lock("")));
    dev->test_modes = {{screen_w, screen_h, 60}, {screen_w, screen_h, 50}, {screen_w, screen_h, 30},
                       {1280, 720, 60}, {1280, 720, 50}};
    if (surfaceless ? !GlContext::instance().init_surfaceless() : !GlContext::instance().init(fd, false)) return 1;
    if (surfaceless) printf("GL renderer: %s\n", "(surfaceless)");

    Rig r;
    r.out = argv[1];
    if (analog) {
        // The analog receiver on, F4 tuned and locked, a search finished: a level
        // on every channel near a few transmitters, two pictures found.
        gnd::AnalogState& a = r.analog.s;
        a.installed = true;
        a.mode = gnd::ANALOG_ON;
        a.freq_mhz = 5800;
        a.locked = true;
        a.cn_db = 21.0f;
        a.quality = 78;
        a.search_finished = true;
        const int tx[] = {5800, 5658, 5917}, pw[] = {85, 55, 35};
        for (int i = 0; i < gnd::kAnalogBandCount * 8; i++) {
            const int f = gnd::kAnalogBands[i / 8].mhz[i % 8];
            int lv = 4 + (i * 7) % 9;
            for (int k = 0; k < 3; k++) lv = std::max(lv, pw[k] - std::abs(f - tx[k]) * 3);
            a.level[i] = (uint8_t)std::clamp(lv, 0, 100);
            a.picture[i] = (f == 5800 || f == 5658) ? 1 : 0;
        }
        r.parts.analog = &r.analog;
    }
    std::atomic<bool> stop{false};
    std::unique_ptr<display::HudLayer> layer;
    if (surfaceless) layer.reset(new PbufferLayer(screen_w, screen_h));
    else layer = platform::make_hud_layer(*dev);
    OSD osd(r.parts, settings, dev, platform::make_canvas(), std::move(layer), 1000, &stop, false);
    r.osd = &osd;
    // The VRX Pro's buzzer, as app/input.cpp says it has one: ALERTS'
    // sounds, as the AR9311 sim's (menu_caps beeper).
    osd.set_has_beeper(true);
    osd.set_frame_hook([](int w, int h) {
        if (!g_want) return;
        g_w = w; g_h = h;
        std::vector<uint8_t> raw((size_t)w * h * 4);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
        g_pixels.resize(raw.size());
        for (int y = 0; y < h; y++)   // bottom row first in GL
            memcpy(&g_pixels[(size_t)y * w * 4], &raw[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
    });
    // The camera's modes, as main() gives them (the VIDEO tab).
    {
        std::vector<std::string> names;
        std::vector<uint32_t> needs;
        for (int i = 0; i < sky::kFpvModeCount; i++) {
            names.push_back(sky::kFpvModes[i].name);
            needs.push_back(sky::kFpvModes[i].need);
        }
        osd.set_video_mode_names(names, sky::default_fpv_mode_index(), needs);
    }
    osd.test_init();
    // Each scene sets its readings at its shot: the 4 Hz hold would show the
    // ones before on one engine and not the other, whose clocks step apart
    // (the hold has its own tests: ui/preferences_tests.cpp, flight_replay_test).
    osd.set_figure_hold_us(0);

    if (scenes_only) {
        // The simulator's scenes, each from the state the one before left:
        // the menu folded, then the scene's link, flight, recording, icons,
        // latency and menu tab set, and a settled frame taken.
        using kestrel_ui::sim::Link;
        const int kRight = 0x103, kLeft = 0x104, kOk = 13, kBack = OSD::kKeyBack;
        bool menu_open = false, picker_only = false;
        const int kDown = 0x102;
        osd.set_video_resolution(1920, 1080);
        for (const auto& sc : kestrel_ui::sim::scenes()) {
            // Back out of it: a tab, then the picker (the picker alone: once).
            if (menu_open) { r.key(kBack); if (!picker_only) r.key(kBack); menu_open = false; picker_only = false; }
            // Arm state and recording let go for a frame (ui/sim_scenes.hpp).
            {
                BfTelem t;
                // With no air unit, none heard - not the scrape of an earlier
                // scene's FC screen (betaflight_osd's DISARMED and ACRO).
                if (sc.link != Link::None) osd.test_set_telem(&t); else osd.test_silence_telem();
                DvrRecorder::instance().test_force_recording(false);
                // The flight controller's screen cleared - over the link, so
                // only with an air unit there: with none, the clear would be
                // the flight controller heard, and an idle scene would show
                // the panels of an aircraft that never was.
                // With none, the screen and what was read off it are let go
                // as when an aircraft goes away (MspOsd::reset_screen), or an
                // earlier scene's text (DISARMED, ACRO) is what it reads.
                if (sc.link != Link::None) r.fc_screen({});
                else osd.test_reset_fc_screen();
                r.frames(50);
            }
            // The scene starts on the clock's 400 ms grid (ui/sim_scenes.hpp):
            // the HUD's clock (get_time_us, CLOCK_MONOTONIC) waited for.
            {
                const uint64_t phase = kestrel_ui::monotonic_us() % kestrel_ui::sim::kPhaseUs;
                if (phase) std::this_thread::sleep_for(std::chrono::microseconds(kestrel_ui::sim::kPhaseUs - phase));
            }
            const auto t0 = std::chrono::steady_clock::now();
            auto elapsed = [&] {
                return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            };
            // The scene's state put on the parts (first: all of it; a step's
            // later: what a step changes, the latency kept unless it moved).
            auto put = [&](const kestrel_ui::sim::Scene& s, const kestrel_ui::sim::Scene* was) {
                const bool up = s.link == Link::Up;
                // A step closing the picker: BACK, as a pilot.
                if (was && was->menu_pick >= 0 && s.menu_pick < 0 && picker_only) {
                    osd.handle_key(kBack); menu_open = picker_only = false;
                }
                // The picture's size as the decoder last gave it
                // (display/renderer.cpp): none before a picture, kept through
                // a loss - as the AR9311 sim's backend.video.
                const bool pictures = up && !s.camera_hot;   // the camera off for heat: none
                if (pictures) osd.set_video_resolution(1920, 1080);
                else if (!was) osd.set_video_resolution(0, 0);
                r.st.link.state = up ? gnd::kLinkUp : 0;
                // The radio reporting (active, stamped each frame: video()),
                // as the AR9311 sim's: its menus' rows need it for an air unit.
                r.st.link.active = s.link != Link::None;
                r.st.link.last_update_ms = kestrel_ui::monotonic_us() / 1000;
                r.st.link.snr = s.snr_db;
                r.st.link.mcs = r.st.link.rx_mcs_val = s.mcs_index();
                r.st.link.rx_data_rate_kbps = (uint32_t)(s.link_mbps * 1000.0f);
                r.st.link.tx_freq = r.st.link.rx_freq = s.freq_mhz;
                r.st.link.bw_step = s.bw_step();
                r.st.link.air_pwr_mw = s.air_mw;
                r.st.link.gains_cur = s.gains_cur; r.st.link.gains_max = s.gains_max;
                r.st.link.fec_error = s.fec_error;
                r.st.video_mbps = pictures ? s.video_mbps : 0.0f;
                r.st.dist_m = up ? s.dist_m : -1;
                r.st.rf_caps = gnd::RF_CAP_POWER | gnd::RF_CAP_MCS | gnd::RF_CAP_BW | gnd::RF_CAP_CHAN;
                r.st.max_bw_mhz = 40;   // a receiver's own default (bsp.hpp), as the AR9311 sim's
                const bool known = s.link != Link::None;
                r.air.info.version = r.air.info.kestrel = known;
                r.air.vtx_temp_valid = known;
                r.air.vtx_cpu_c = s.vtx_c;
                r.air.vtx_camera_hot = known && s.camera_hot;
                r.air.low_power = s.standby;
                if (!was || was->p1_fov != s.p1_fov || was->lite_1080p120 != s.lite_1080p120 ||
                    was->lite_1080p50 != s.lite_1080p50) {
                    sim_p1_fov(r.camera.s, r.air, s.p1_fov);
                    r.air.features = 0;
                    if (s.lite_1080p120) sim_lite(r.camera.s, r.air, 9);
                    if (s.lite_1080p50) sim_lite(r.camera.s, r.air, 6);
                    r.camera.publish();
                }
                r.video_on = pictures;
                r.lat_ms = s.latency_ms;
                r.strips = s.strips;
                for (int i = 0; i < kLatSlices; i++) r.strip_ms[i] = s.strip_ms[i];
                if (!was || was->latency_ms != s.latency_ms || was->strips != s.strips) osd.test_clear_latency();
                osd.test_set_local(s.vrx_temp_c, s.vrx_volts);
                if (s.link == Link::Lost) {
                    // The flight controller's telemetry came over the link:
                    // it stops, its last values left to age (as the AR9311
                    // sim's flight stamp does).
                    osd.test_freeze_telem();
                } else if (known) {
                    BfTelem t;
                    t.arm = s.arm;
                    t.have_timer = s.timer_s >= 0; t.timer_s = s.timer_s < 0 ? 0 : s.timer_s;
                    t.have_cell_v = s.cell_v > 0; t.cell_v = s.cell_v;
                    t.have_amps = s.amps > 0; t.amps = s.amps;
                    t.batt_alert = s.batt_alert;
                    osd.test_set_telem(&t);
                } else {
                    osd.test_silence_telem();
                }
                DvrRecorder::instance().test_force_recording(s.recording, s.rec_direct);
                if (!was || was->usb_storage != s.usb_storage)
                    osd.test_usb_storage(s.usb_storage ? "on SD card, 31.9 GB" : "off turned off");
                wifi_ap_test_force(s.wifi);
                if (!was || was->theme != s.theme || was->hud != s.hud ||
                    was->bf_osd != s.bf_osd || was->debug != s.debug || was->resources != s.resources ||
                    was->hud_height != s.hud_height || was->hud_inset != s.hud_inset)
                    osd.test_take_prefs(s.prefs());
                osd.test_set_resources(s.ui_rate, s.res);
                if (!s.bf_text.empty() && (!was || was->bf_text != s.bf_text)) {
                    std::vector<std::pair<std::pair<int, int>, std::string>> lines;
                    for (const auto& l : s.bf_text) lines.push_back({l.first, l.second});
                    r.fc_screen(lines);
                }
                r.publish();
            };
            kestrel_ui::sim::Scene state = sc.at(0);
            size_t applied = sc.steps_by(0);
            put(state, nullptr);
            // Pictures until ms from the start, each step put on at its time.
            auto run_to = [&](int ms) {
                for (;;) {
                    const int now_ms = elapsed();
                    if (sc.steps_by(now_ms) != applied) {
                        applied = sc.steps_by(now_ms);
                        const auto next = sc.at(now_ms);
                        put(next, &state);
                        state = next;
                    }
                    if (now_ms >= ms) return;
                    int until = ms;
                    for (const auto& st : sc.steps) if (st.at_ms > now_ms && st.at_ms < until) until = st.at_ms;
                    r.video(std::max(1, until - now_ms));
                }
            };
            r.video(300);
            if (sc.menu_tab < 0 && sc.menu_pick >= 0) {
                // The picker alone: OK, then the side.
                r.key(kOk, 150);
                r.key(sc.menu_pick == 0 ? kLeft : kRight, 300);
                menu_open = picker_only = true;
            }
            if (sc.menu_tab >= 0) {
                // From the picker, as a pilot: OK, the side, OK, to its first tab, then along.
                const std::vector<int> tabs = sc.ground_tab() ? std::vector<int>{2, 3, 4, 8, 5}
                                                              : std::vector<int>{0, 1, 7, 6};
                r.key(kOk, 150);
                r.key(sc.ground_tab() ? kLeft : kRight, 150);
                r.key(kOk, 150);
                for (int i = 0; i < 5; i++) r.key(kLeft, 60);
                for (size_t i = 0; i < tabs.size() && tabs[i] != sc.menu_tab; i++) r.key(kRight, 60);
                for (int i = 0; i < sc.menu_row; i++) r.key(kDown, 60);
                menu_open = true;
            }
            // Taken at its shot times from the start (whatever the frames cost here).
            const auto times = sc.shot_times();
            for (size_t i = 0; i < times.size(); i++) {
                run_to(times[i]);
                r.scene_shot(sc.shot_name(i).c_str(), 0);
            }
        }
        DvrRecorder::instance().test_force_recording(false);
        stop = true;
        return 0;
    }
    if (analog) {
        const int kUp = 0x101, kDown = 0x102, kRight = 0x103, kOk = 13;
        r.publish();
        r.analog.publish();
        r.frames(500);
        r.key(kOk);                    // the canopy
        r.key(kRight);                 // its right blade, the analog receiver's
        r.key(kOk);                    // RADIO, its first tab
        r.key(kDown);                  // Channel
        r.key(kOk, 800);
        r.shot("analog_spectrum");            // on F4, the channel tuned
        for (int i = 0; i < 8; i++) r.key(kDown, 150);
        r.shot("analog_spectrum_view");       // past band X: VIEW
        r.key(kOk, 800);
        r.shot("analog_grid_view");
        r.key(kUp);
        r.key(kUp);
        r.key(kRight);
        r.shot("analog_grid");
        for (int i = 0; i < 11; i++) r.key(kUp, 150);
        r.key(kRight);
        r.shot("analog_grid_found");          // the SCAN row, the first picture found
        r.key(OSD::kKeyBack, 200);            // closed, and at once opened again: still GRID
        r.key(kOk, 800);
        r.shot("analog_grid_reopened");
        stop = true;
        return 0;
    }

    // No air unit yet: the idle screen.
    r.publish();
    r.frames(500);
    r.shot((style + "_idle").c_str());

    // An air unit linked, and its picture: the HUD over the video.
    r.st.link.state = gnd::kLinkUp;
    r.st.link.snr = 24.5f;
    r.st.link.mcs = 8;
    r.st.link.tx_freq = r.st.link.rx_freq = 5800;
    r.st.link.bw_step = 4;
    r.st.link.air_pwr_mw = 25;
    r.st.video_mbps = 18.0f;
    r.st.dist_m = 42;
    r.air.info.version = true;
    r.air.info.kestrel = true;
    r.air.vtx_temp_valid = true;
    r.air.vtx_cpu_c = 55.0f;
    r.st.rf_caps = gnd::RF_CAP_POWER | gnd::RF_CAP_MCS | gnd::RF_CAP_BW | gnd::RF_CAP_CHAN;
    r.st.max_bw_mhz = 40;   // a receiver's own default (bsp.hpp), as the AR9311 sim's
    r.publish();
    osd.set_video_resolution(1920, 1080);
    // The FC's own screen over it (HUD > Betaflight OSD).
    r.fc_screen({{{1, 2}, "ACRO"}, {{1, 45}, "16.4V"}, {{18, 2}, "00:42"}, {{18, 44}, "12.3A"}, {{9, 24}, "DISARMED"}});
    r.video(2500);
    r.shot((style + "_live").c_str());
    auto weak_link = [&] {
        // A weaker link: MCS 5 on 10 MHz, half the range left - the amber
        // edge and the VIDEO track's colour.
        r.st.link.rx_mcs_val = 7;
        r.st.link.bw_step = 3;
        r.publish();
        r.video(1500);
        r.shot((style + "_weak").c_str());
    };
    // HUD > Trick Score, last so the shots before it are as they were: armed, a double backflip
    // landed, a roll after it (a combo of two, its time running), then disarmed - the card.
    auto tricks = [&] {
        auto& tk = motion::Tricks::get();
        auto land = [&](motion::TrickKind kind, int turns, int dir) {
            motion::Trick t;
            t.kind = kind;
            t.turns = turns;
            t.dir = dir;
            t.points = motion::trick_points(kind, turns);
            motion::trick_name(kind, turns, dir, t.name, sizeof(t.name));
            tk.test_land(t, (int64_t)get_time_ms());
        };
        tk.set_best(2400);
        tk.set_armed(1, (int64_t)get_time_ms());
        land(motion::TrickKind::kFlip, 2, 1);
        r.shot((style + "_trick").c_str());
        land(motion::TrickKind::kRoll, 1, 1);
        r.shot((style + "_trick_combo").c_str());
        tk.set_armed(0, (int64_t)get_time_ms());
        r.shot((style + "_trick_card").c_str());
    };
    if (style != "canopy") {
        weak_link();
        tricks();
        stop = true;
        return 0;
    }

    // The menu: OK wakes the canopy, OK unfolds the blade picked, Left and
    // Right go between its tabs, Down walks a tab's rows, Back folds it.
    const int kUp = 0x101, kDown = 0x102, kRight = 0x103, kLeft = 0x104, kOk = 13, kBack = OSD::kKeyBack;
    r.key(kOk);
    r.shot("menu_awake");
    r.key(kOk);                     // on RADIO, the side's first open
    r.key(kLeft);
    // A P1 Air: its info's cam_ctrl (Scene and Focus greyed), White Balance
    // held at Lock; Max Exposure taken, Strips listed.
    r.air.cam_settings = air::cam_settings_of("rotate,ev,wb,wb_lock,sat,contrast,sharpness,3dnr");
    r.air.features = 0x1000 | 0x2000;
    r.camera.s.awb = -1;
    r.camera.s.camera_n++;
    r.camera.publish();
    r.shot("menu_air_video_p1");
    r.camera.s.awb = 0;
    r.camera.s.camera_n++;
    r.camera.publish();
    r.air.cam_settings = air::kCamAll;
    r.air.features = 0;                 // tab0: no Strips or Max Exposure row
    for (int i = 0; i < 4; i++) {   // the air unit's: VIDEO, RADIO, SERIAL, INFO
        char name[32];
        snprintf(name, sizeof(name), "menu_air_tab%d", i);
        r.shot(name);
        r.key(kRight);
    }
    for (int i = 0; i < 2; i++) r.key(kLeft);   // RADIO
    for (int i = 0; i < 3; i++) r.key(kDown);
    r.shot("menu_radio_rows");
    for (int i = 0; i < 3; i++) r.key(kUp);
    // RADIO > Channel: the channel page, over a scan of the band.
    {
        gnd::ScanSample sc;
        sc.chan_num = 8;
        sc.work_chan = 3;
        for (int i = 0; i < sc.chan_num; i++) {
            sc.freq_mhz[i] = 5740 + 20 * i;
            sc.power_dbm[i] = -95 + 7 * (i % 4);
            sc.usable[i] = 1;
        }
        sc.last_update_ms = kestrel_ui::monotonic_us() / 1000;   // fresh: the page opens on one
        r.radio.scan(sc);
    }
    r.key(kOk, 800);
    r.shot("channel_page");
    r.key(kBack);
    r.key(kBack);
    r.key(kLeft);
    r.shot("menu_ground_picked");
    r.key(kOk);
    for (int i = 0; i < 4; i++) {   // the goggle's: HUD, DISPLAY, DVR, SYSTEM
        char name[32];
        snprintf(name, sizeof(name), "menu_ground_tab%d", i);
        r.shot(name);
        r.key(kRight);
    }
    r.key(kBack);                   // a tab's Back closes the canopy: a second would open the gallery
    r.shot("live_after_menu");
    weak_link();

    // The gallery, given recordings of its own (HUD_SHOT_DVR: a folder of
    // recordings with their thumbnails, made by the caller): Back on the live
    // picture opens it on the live tile, Left goes to a recording, Right past
    // the live tile to the stats tile, OK opens the stats screen. The stats
    // tile and screen chart this run's timing, so those two are not the same
    // between runs; the others are.
    if (const char* dvr = getenv("HUD_SHOT_DVR")) {
        dvr_lib::set_dir(dvr);
        r.key(kBack, 1500);
        r.shot("gallery_live");
        r.key(kLeft, 1200);
        r.shot("gallery_recording");
        // Down on a recording: the delete question, CANCEL lit, then DELETE.
        r.key(kDown, 800);
        r.shot("gallery_delete");
        r.key(kRight, 400);
        r.shot("gallery_delete_lit");
        r.key(kBack, 800);
        r.key(kRight, 1200);
        r.key(kRight, 1200);
        r.shot("gallery_stats_tile");
        r.key(kOk, 1500);
        r.shot("gallery_stats_screen");
        r.key(kBack, 1500);
        r.key(kBack, 1500);
        r.shot("gallery_closed");
    }
    tricks();

    stop = true;
    return 0;
}
