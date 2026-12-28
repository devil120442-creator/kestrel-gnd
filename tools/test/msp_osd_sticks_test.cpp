// The radio's sticks as the flight controller gives them (MspOsd::sticks):
// MSP_RC, MSP_STATUS' arming disable flags and MSP_MODE_RANGES, laid out as
// Betaflight sends them.
#include <cstdint>
#include <cstdio>
#include <vector>
#include "msp/msp_osd.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void status(MspOsd& o, bool armed, uint32_t disable, int extra = 0, int flags = 30) {
    std::vector<uint8_t> p(16, 0);
    p[6] = armed;
    p[15] = (uint8_t)extra;                       // that many more bytes of mode flags
    for (int i = 0; i < extra; i++) p.push_back(0xff);
    p.push_back((uint8_t)flags);
    for (int i = 0; i < 4; i++) p.push_back((uint8_t)(disable >> 8 * i));
    p.push_back(0);
    o.handle_msp_frame(101, p.data(), p.size());
}
static void rc(MspOsd& o, uint16_t roll, uint16_t pitch, uint16_t yaw, uint16_t throttle) {
    const uint16_t v[8] = {roll, pitch, yaw, throttle, 1000, 2000, 1500, 1500};
    uint8_t p[16];
    for (int i = 0; i < 8; i++) { p[2 * i] = (uint8_t)v[i]; p[2 * i + 1] = (uint8_t)(v[i] >> 8); }
    o.handle_msp_frame(105, p, sizeof p);
}
static void ranges(MspOsd& o, bool arm_switch, int off_aux = -1, int from = 0, int to = 48, int also_aux = -1) {
    uint8_t p[80] = {0};                          // 20 entries; an unused one is ARM's id, its range empty
    p[0] = 1; p[1] = 1; p[2] = 32; p[3] = 48;     // ANGLE on AUX2
    if (arm_switch) { p[4] = 0; p[5] = 0; p[6] = 32; p[7] = 48; }
    if (off_aux >= 0) { p[8] = 51; p[9] = (uint8_t)off_aux; p[10] = (uint8_t)from; p[11] = (uint8_t)to; }
    if (also_aux >= 0) { p[12] = 51; p[13] = (uint8_t)also_aux; p[14] = 32; p[15] = 48; }
    o.handle_msp_frame(34, p, sizeof p);
}

int main() {
    const uint32_t kCms = 1u << 14, kThrottle = 1u << 7, kArmSwitch = 1u << 29;
    MspOsd o;
    CHECK(!o.sticks().usable());
    o.handle_msp_frame(2, (const uint8_t*)"BTFL", 4);
    status(o, false, kThrottle);
    rc(o, 1100, 1200, 1300, 1400);
    CHECK(!o.sticks().usable());                  // the arm switch not known yet
    ranges(o, true);
    StickSample s = o.sticks();
    CHECK(s.usable());
    CHECK(s.roll == 1100 && s.pitch == 1200 && s.yaw == 1300 && s.throttle == 1400);
    status(o, false, kThrottle | kCms);           CHECK(!o.sticks().usable() && o.sticks().fc_menu);
    status(o, false, kArmSwitch, 3);              CHECK(o.sticks().usable());       // the flags past more mode bytes
    status(o, false, kCms, 3);                    CHECK(o.sticks().fc_menu);
    status(o, true, 0);                           CHECK(!o.sticks().usable());
    status(o, false, 0);                          CHECK(o.sticks().usable());
    ranges(o, false);                             CHECK(!o.sticks().usable() && !o.sticks().arm_switch);
    ranges(o, true);                              CHECK(o.sticks().usable());
    // STICK COMMANDS DISABLE: rc() has AUX1 at 1000, AUX2 at 2000, AUX3 at 1500.
    CHECK(!o.sticks().commands_off);                                    // no range of it
    ranges(o, true, 0);               CHECK(o.sticks().commands_off);   // the full width: always on
    ranges(o, true, 1, 32, 48);       CHECK(o.sticks().commands_off);   // 1700-2100, the switch up
    ranges(o, true, 0, 32, 48);       CHECK(!o.sticks().commands_off);  // ... down
    ranges(o, true, 0, 4, 48);        CHECK(o.sticks().commands_off);   // from 1000, at 1000
    ranges(o, true, 0, 0, 4);         CHECK(!o.sticks().commands_off);  // to 1000: not at 1000
    ranges(o, true, 0, 0, 48, 1);     CHECK(o.sticks().commands_off);   // two ranges, both on
    ranges(o, true, 0, 0, 48, 0);     CHECK(!o.sticks().commands_off);  // one of them: not known to be
    ranges(o, true, 9);               CHECK(!o.sticks().commands_off);  // a channel not sent
    ranges(o, true);                  CHECK(!o.sticks().commands_off && o.sticks().usable());
    // A status that stops before the arming flags does not say: left alone.
    const uint8_t old_status[11] = {0};
    o.handle_msp_frame(101, old_status, sizeof old_status);
    CHECK(!o.sticks().usable() && o.sticks().fc_menu);
    status(o, false, 0);
    o.handle_msp_frame(2, (const uint8_t*)"INAV", 4);
    CHECK(!o.sticks().usable());
    o.handle_msp_frame(2, (const uint8_t*)"BTFL", 4);
    CHECK(o.sticks().usable());
    // Another aircraft: nothing of the last one's.
    o.reset_screen();
    CHECK(!o.sticks().usable() && !o.sticks().fresh && !o.sticks().arm_switch);
    if (!fails) std::puts("msp sticks: all good");
    return fails != 0;
}
