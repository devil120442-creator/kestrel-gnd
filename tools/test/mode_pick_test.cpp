// Host test of Screen Mode Auto (display/kms/mode_follow.h). The first mode,
// the screen's alone: 1080p above 60 Hz, 720p above 60 Hz, another 16:9 size
// above 60 Hz, 1080p60, 720p60, the fastest first. The order kestrel-gnd falls
// back along. And the live re-pick at a size for the camera's frame rate.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "display/kms/mode_follow.h"

static int fails;

struct M { int w, h; double hz; bool interlaced; };

// A mode with timings that give hz exactly enough (vrefresh rounded, as the
// kernel does).
static drmModeModeInfo mode(const M& d) {
    drmModeModeInfo m;
    std::memset(&m, 0, sizeof(m));
    m.hdisplay = (uint16_t)d.w;
    m.vdisplay = (uint16_t)d.h;
    m.htotal = (uint16_t)(d.w + 160);
    m.vtotal = (uint16_t)(d.h + 45);
    m.clock = (uint32_t)(d.hz * m.htotal * m.vtotal / 1000.0 + 0.5);
    m.vrefresh = (uint32_t)(modeset_mode_hz(&m) + 0.5);
    if (d.interlaced) m.flags |= DRM_MODE_FLAG_INTERLACE;
    return m;
}

struct Screen {
    std::vector<drmModeModeInfo> modes;
    drmModeConnector c;
    explicit Screen(const std::vector<M>& list) {
        for (const M& d : list) modes.push_back(mode(d));
        std::memset(&c, 0, sizeof(c));
        c.count_modes = (int)modes.size();
        c.modes = modes.data();
    }
    explicit Screen(const std::vector<drmModeModeInfo>& list) : modes(list) {
        std::memset(&c, 0, sizeof(c));
        c.count_modes = (int)modes.size();
        c.modes = modes.data();
    }
    std::string name(int i) const {
        if (i < 0) return "none";
        char b[32];
        std::snprintf(b, sizeof(b), "%dx%d@%u", modes[i].hdisplay, modes[i].vdisplay, modes[i].vrefresh);
        return b;
    }
    std::string order(int max, const kms_edid_caps* caps = nullptr) const {
        int o[32];
        const int n = modeset_auto_order(&c, caps, o, max);
        std::string s;
        for (int k = 0; k < n; k++) s += (k ? " " : "") + name(o[k]);
        return s;
    }
};

// A mode with the screen's exact timings (clock kHz, totals).
static drmModeModeInfo timing(int w, int h, uint32_t clock, int htotal, int vtotal) {
    drmModeModeInfo m;
    std::memset(&m, 0, sizeof(m));
    m.hdisplay = (uint16_t)w;
    m.vdisplay = (uint16_t)h;
    m.htotal = (uint16_t)htotal;
    m.vtotal = (uint16_t)vtotal;
    m.clock = clock;
    m.vrefresh = (uint32_t)(modeset_mode_hz(&m) + 0.5);
    return m;
}

// The EDID the HDZero goggles' HDMI input (IT66021) presents, from their
// firmware (hd-zero/hdzero-goggle src/driver/it66021.c, 2026-12-04): Range
// Limits 48-122 Hz, 15-80 kHz, 160 MHz; its fourth detailed timing, labelled
// "960x720 @ 100 Hz", decodes as 1920x1080 at 99.3 Hz, 245.76 MHz.
static const uint8_t hdzero_edid[256] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x26, 0x85, 0x02, 0x66, 0x01, 0x68, 0x00, 0x00,
    0x00, 0x17, 0x01, 0x03, 0x80, 0x73, 0x41, 0x78, 0x2a, 0x7c, 0x11, 0x9e, 0x59, 0x47, 0x9b, 0x27,
    0x10, 0x50, 0x54, 0x00, 0x00, 0x00, 0x81, 0xc0, 0x81, 0xe8, 0xd1, 0xc0, 0x01, 0x01, 0x01, 0x01,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x3a, 0x80, 0xd0, 0x72, 0x38, 0x2d, 0x40, 0x58, 0x2c,
    0x45, 0x00, 0x10, 0x09, 0x00, 0x00, 0x00, 0x1e, 0x01, 0x1d, 0x00, 0x72, 0x51, 0xd0, 0x1e, 0x20,
    0x6e, 0x28, 0x55, 0x00, 0x10, 0x09, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x49,
    0x54, 0x45, 0x36, 0x38, 0x30, 0x32, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd,
    0x00, 0x30, 0x7a, 0x0f, 0x50, 0x10, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x2c,
    0x02, 0x03, 0x17, 0x74, 0x44, 0x84, 0x9f, 0xa9, 0x90, 0x23, 0x09, 0x07, 0x07, 0x83, 0x01, 0x00,
    0x00, 0x65, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x29, 0x1d, 0x00, 0x72, 0x51, 0xd0, 0x1e, 0x20, 0x6e,
    0x28, 0x55, 0x00, 0x10, 0x09, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x60, 0x80, 0x18, 0x71, 0x38, 0x2d,
    0x40, 0x58, 0x2c, 0x45, 0x00, 0x10, 0x09, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x47,
};

static void expect(int line, const std::string& got, const char* want) {
    if (got != want) { fails++; std::printf("FAIL line %d: got %s, want %s\n", line, got.c_str(), want); }
}

// Auto's first mode.
#define PICK(want, list) do { Screen s(list); expect(__LINE__, s.name(modeset_pick_auto(&s.c, nullptr)), want); } while (0)
// Auto's whole order, "a b c".
#define ORDER(want, list) do { Screen s(list); expect(__LINE__, s.order(32), want); } while (0)
// The live re-pick at w x h for fps.
#define RATE(want, list, fps, w, h) do { Screen s(list); \
    expect(__LINE__, s.name(modeset_pick_rate(&s.c, fps, w, h, nullptr)), want); } while (0)

int main() {
    using V = std::vector<M>;

    // The user's rules: 1080p60 over 720p60, 720p100 over 1080p60, 1080p100+
    // over 720p100+.
    PICK("1920x1080@60", V({{1280, 720, 60, 0}, {1920, 1080, 60, 0}}));
    PICK("1280x720@100", V({{1920, 1080, 60, 0}, {1280, 720, 100, 0}, {1280, 720, 60, 0}}));
    PICK("1920x1080@100", V({{1280, 720, 240, 0}, {1920, 1080, 100, 0}, {1280, 720, 120, 0}}));

    // A 1080p240 monitor: the fastest 1080p, over 4K and fast small modes.
    const V mon = {{3840, 2160, 60, 0}, {1920, 1080, 240, 0}, {1920, 1080, 144, 0},
                   {1920, 1080, 120, 0}, {1920, 1080, 100, 0}, {1920, 1080, 60, 0},
                   {1280, 720, 360, 0}, {1024, 768, 300, 0}, {640, 480, 360, 0}};
    PICK("1920x1080@240", mon);
    ORDER("1920x1080@240 1920x1080@144 1920x1080@120 1920x1080@100 1280x720@360 "
          "1920x1080@60 3840x2160@60 640x480@360 1024x768@300", mon);
    PICK("1920x1080@180", V({{1920, 1080, 180, 0}, {1920, 1080, 165, 0}, {1920, 1080, 60, 0}}));

    // The goggle's headset (CPO1F41) and panel (BOE 1080).
    PICK("1920x1080@120", V({{1920, 1080, 120, 0}, {1920, 1080, 60, 0}, {1280, 720, 60, 0}}));
    PICK("1920x1080@120", V({{1920, 1080, 120, 0}, {1920, 1080, 100, 0}, {1920, 1080, 60, 0}}));

    // A TV: 1080p only at 60, 720p at 100; interlaced left out.
    ORDER("1280x720@100 1920x1080@60 1920x1080@50 1280x720@60",
          V({{1920, 1080, 60, 0}, {1920, 1080, 50, 0}, {1280, 720, 100, 0}, {1280, 720, 60, 0},
             {1920, 1080, 60, 1}}));

    // No fast 1080p or 720p: another 16:9 size above 60 Hz, 720 lines or
    // more, before 1080p60 (the closest to 1080 lines on a tie); under 720
    // lines it does not beat 1080p60.
    PICK("2560x1440@144", V({{2560, 1440, 144, 0}, {1920, 1080, 60, 0}, {1366, 768, 75, 0}}));
    PICK("1600x900@144", V({{2560, 1440, 144, 0}, {1600, 900, 144, 0}, {1920, 1080, 60, 0}}));
    PICK("1920x1080@60", V({{1920, 1080, 60, 0}, {1280, 720, 60, 0}, {854, 480, 120, 0}}));

    // 16:10 and 4:3 only count without any 16:9 mode.
    PICK("1920x1080@60", V({{1920, 1200, 144, 0}, {1600, 1200, 120, 0}, {1920, 1080, 60, 0}}));
    PICK("1280x800@144", V({{1920, 1200, 60, 0}, {1920, 1200, 120, 0}, {1280, 800, 144, 0}}));

    // Nothing above 60 Hz: 1080p, else 720p, else the size closest to 1080p.
    PICK("1920x1080@60", V({{3840, 2160, 60, 0}, {1920, 1080, 60, 0}, {1920, 1080, 50, 0}, {1280, 720, 60, 0}}));
    PICK("1280x720@60", V({{3840, 2160, 60, 0}, {1280, 720, 60, 0}}));
    PICK("2560x1440@60", V({{3840, 2160, 60, 0}, {2560, 1440, 60, 0}}));

    // 59.94 and 60: 60 first. Interlaced only: nothing usable.
    PICK("1920x1080@60", V({{1920, 1080, 59.94, 0}, {1920, 1080, 60.0, 0}}));
    PICK("none", V({{1920, 1080, 60, 1}}));

    // The live re-pick for the camera at the size Auto chose: above 60 Hz,
    // in step if it can, else the fastest.
    RATE("1920x1080@100", mon, 100, 1920, 1080);
    RATE("1920x1080@240", mon, 120, 1920, 1080);
    RATE("1920x1080@240", mon, 60, 1920, 1080);    // 240 is in step with 60
    RATE("1920x1080@240", mon, 90, 1920, 1080);    // none in step: the fastest
    RATE("1920x1080@240", mon, 0, 1920, 1080);     // Refresh Sync FOLLOW: the fastest
    RATE("1920x1080@144", V({{1920, 1080, 60, 0}, {1920, 1080, 144, 0}}), 60, 1920, 1080);
    // A 50 fps camera: 100 Hz, twice each picture, over the faster 120 and
    // over 50 Hz itself; none in step above 60, the fastest.
    RATE("1920x1080@100", V({{1920, 1080, 120, 0}, {1920, 1080, 100, 0}, {1920, 1080, 60, 0}, {1920, 1080, 50, 0}}),
         50, 1920, 1080);
    RATE("1280x720@100", V({{1280, 720, 100, 0}, {1280, 720, 60, 0}, {1280, 720, 50, 0}}), 50, 1280, 720);
    RATE("1920x1080@120", V({{1920, 1080, 120, 0}, {1920, 1080, 60, 0}}), 50, 1920, 1080);

    // The order cut at max is still the order's start.
    {
        Screen s(mon);
        expect(__LINE__, s.order(3), "1920x1080@240 1920x1080@144 1920x1080@120");
    }

    // HDZero goggles: the kernel's list from their EDID (sorted bigger,
    // faster first, as drm_mode_sort does) - the 1080p99 detailed timing, the
    // 1080p50 one, CEA 1080p60, CEA 720p100 (VIC 41, what their HDMI input
    // takes at 100 Hz), its own 720p60.3, CEA 720p60 and 720p50. Its 1080p99
    // is over the 160 MHz and 80 kHz its Range Limits allow: Auto starts on
    // 720p100, and 1080p99 is tried last. Without the caps, 1080p99 first.
    {
        kms_edid_caps caps;
        kms_edid_parse(hdzero_edid, sizeof hdzero_edid, &caps);
        expect(__LINE__, std::to_string(caps.max_pclk_khz) + " " + std::to_string(caps.hmax_khz) + " " +
                             std::to_string(caps.vmax_hz) + " " + std::to_string(caps.max_tmds_khz),
               "160000 80 122 0");
        Screen s(std::vector<drmModeModeInfo>{
            timing(1920, 1080, 245760, 2200, 1125), timing(1920, 1080, 148500, 2200, 1125),
            timing(1920, 1080, 148500, 2640, 1125), timing(1280, 720, 148500, 1980, 750),
            timing(1280, 720, 74650, 1650, 750), timing(1280, 720, 74250, 1650, 750),
            timing(1280, 720, 74250, 1980, 750)});
        expect(__LINE__, s.name(modeset_pick_auto(&s.c, &caps)), "1280x720@100");
        expect(__LINE__, s.name(modeset_pick_auto(&s.c, nullptr)), "1920x1080@99");
        expect(__LINE__, s.order(32, &caps),
               "1280x720@100 1920x1080@60 1920x1080@50 1280x720@60 1280x720@60 1280x720@50 1920x1080@99");
        // No EDID (all caps zero): nothing ruled out, the order as before.
        kms_edid_caps none;
        kms_edid_parse(nullptr, 0, &none);
        expect(__LINE__, s.name(modeset_pick_auto(&s.c, &none)), "1920x1080@99");
    }

    // An HDMI screen whose EDID could not be read: 1080p60's standard timing
    // rather than the 1024x768 the kernel makes up; its own list where that
    // has a 1080p or 720p; never with an EDID, nor on a built-in panel.
    {
        kms_edid_caps none, some;
        kms_edid_parse(nullptr, 0, &none);
        kms_edid_parse(hdzero_edid, sizeof hdzero_edid, &some);
        Screen vga(V({{1024, 768, 60, 0}, {800, 600, 60, 0}})), hd(V({{1280, 720, 60, 0}, {1024, 768, 60, 0}})), empty(V{});
        for (Screen* s : {&vga, &hd, &empty}) s->c.connector_type = DRM_MODE_CONNECTOR_HDMIA;
        drmModeModeInfo m;
        auto blind = [&](Screen& s, const kms_edid_caps& c) {
            return modeset_blind_mode(&s.c, &c, &m) ? std::to_string(m.hdisplay) + "x" + std::to_string(m.vdisplay) + " " +
                                                          std::to_string(m.clock) : std::string("no");
        };
        expect(__LINE__, blind(vga, none), "1920x1080 148500");
        expect(__LINE__, blind(empty, none), "1920x1080 148500");
        expect(__LINE__, blind(hd, none), "no");
        expect(__LINE__, blind(vga, some), "no");
        vga.c.connector_type = DRM_MODE_CONNECTOR_DSI;
        expect(__LINE__, blind(vga, none), "no");
    }

    std::printf(fails ? "mode_pick_test: %d failed\n" : "mode_pick_test: all passed\n", fails);
    return fails ? 1 : 0;
}
