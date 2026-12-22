// Host test of display/kms/edid_caps.h: what screen calibration reads from an
// EDID - Range Limits, the HDMI VSDBs, VRR, SCDC - on an EDID built to say what
// an AW3225QF's says (its own carries its serial number), and what it rules out.
//   g++ -std=c++17 -I. -o edid_caps_test tools/test/edid_caps_test.cpp
#include <cmath>
#include <cstdio>
#include <cstring>
#include "display/kms/edid_caps.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// Base block with a Range Limits descriptor; a CTA block with an HDMI 1.4 VSDB,
// an HDMI Forum VSDB and (optionally) a FreeSync VSDB.
static void make(uint8_t *e, bool range, bool hdmi, bool hf, bool amd) {
    std::memset(e, 0, 256);
    if (range) {
        uint8_t *d = e + 54 + 18;                 // the second descriptor
        d[3] = 0xFD;
        d[4] = 0x08;                              // H max + 255
        d[5] = 48; d[6] = 240; d[7] = 27; d[8] = 255; d[9] = 243;   // 48-240 Hz, 27-510 kHz, 2430 MHz
    }
    uint8_t *x = e + 128;
    x[0] = 0x02; x[1] = 3;
    size_t i = 4;
    if (hdmi) { const uint8_t b[] = {0x67, 0x03, 0x0C, 0x00, 0x10, 0x00, 0x00, 68}; std::memcpy(x + i, b, sizeof b); i += sizeof b; }
    if (hf) {   // OUI C45DD8, v1, 600 MHz, SCDC, -, -, VRR 48-240
        const uint8_t b[] = {0x6A, 0xD8, 0x5D, 0xC4, 0x01, 120, 0x80, 0x00, 0x00, 48, 240};
        std::memcpy(x + i, b, sizeof b); i += sizeof b;
    }
    if (amd) { const uint8_t b[] = {0x68, 0x1A, 0x00, 0x00, 0x01, 0x01, 40, 144}; std::memcpy(x + i, b, sizeof b); i += sizeof b; }
    x[2] = (uint8_t)i;                            // where DTDs would start
}

int main() {
    uint8_t e[256];
    kms_edid_caps c;
    make(e, true, true, true, false);
    kms_edid_parse(e, sizeof e, &c);
    CHECK(c.range_said && c.vmin_hz == 48 && c.vmax_hz == 240 && c.hmax_khz == 510 && c.max_pclk_khz == 2430000);
    CHECK(c.max_tmds_khz == 600000);              // the HDMI Forum's, over the 1.4 block's 340
    CHECK(c.scdc && c.vrr_min_hz == 48 && c.vrr_max_hz == 240);
    // Its 1080p240 (584.64 MHz, 2100 x 1160), the FAST 100 from it, the
    // standard 1080p100: all allowed; 100 Hz inside the VRR range.
    CHECK(kms_edid_allows(&c, 584640, 2100, 1160));
    CHECK(kms_edid_allows(&c, 584640, 2100, 2784));
    CHECK(kms_edid_allows(&c, 297000, 2640, 1125));
    CHECK(kms_edid_vrr_covers(&c, 100) && !kms_edid_vrr_covers(&c, 30));
    // Ruled out: over the TMDS rate, past the line rate, under 48 Hz.
    CHECK(!kms_edid_allows(&c, 700000, 2200, 1125));
    CHECK(!kms_edid_allows(&c, 594000, 1100, 2000));   // 540 kHz lines
    CHECK(!kms_edid_allows(&c, 148500, 2200, 3375));   // 20 Hz
    CHECK(!kms_edid_allows(&c, 0, 2200, 1125));
    // HDMI 1.4 only: 340 MHz, no SCDC, no VRR; no Range Limits: nothing else ruled.
    make(e, false, true, false, false);
    kms_edid_parse(e, sizeof e, &c);
    CHECK(!c.range_said && c.max_tmds_khz == 340000 && !c.scdc && !c.vrr_max_hz);
    CHECK(kms_edid_allows(&c, 297000, 2640, 1125));
    CHECK(!kms_edid_allows(&c, 584640, 2100, 2784));   // over 340 MHz
    CHECK(!kms_edid_vrr_covers(&c, 100));
    // FreeSync's range where there is no HDMI Forum one.
    make(e, false, true, false, true);
    kms_edid_parse(e, sizeof e, &c);
    CHECK(c.vrr_min_hz == 40 && c.vrr_max_hz == 144 && kms_edid_vrr_covers(&c, 100));
    // XR glasses: a base block and nothing else - nothing said, nothing ruled out.
    std::memset(e, 0, sizeof e);
    kms_edid_parse(e, 128, &c);
    CHECK(!c.range_said && !c.max_tmds_khz && !c.scdc && kms_edid_allows(&c, 297000, 2640, 1125));
    CHECK(c.read);
    kms_edid_parse(nullptr, 0, &c);
    CHECK(!c.range_said && !c.read);
    std::printf(fails ? "edid_caps_test: %d FAILED\n" : "edid_caps_test: all passed\n", fails);
    return fails != 0;
}
