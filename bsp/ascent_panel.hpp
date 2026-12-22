#pragma once
#include <cstdint>
#include <linux/input-event-codes.h>

#include "bsp/ascent_board.hpp"

namespace bsp::ascent_panel {
// The AR9311 receivers' front panels. Each board has its own wiring and its
// own key map, in its own block below; bsp/ascent_board.hpp says which
// board this is, and one without a block here gets no panel. These are
// board facts, not Linux device enumeration.
// OkBack is a raw key only, never an event: a tap is OK, a hold is Back. Only
// a board whose map names it has that behaviour (the SteadyDigital's back key).
// Screen: Back held 8 s (platform/panel_logic.hpp), 720p60 <-> 1080p60.
enum class Key { None, Up, Down, Left, Right, Ok, Back, Rec, Link, Upgrade, OkBack, Screen };

// A polled evdev board's key map: one entry per key, an evdev key code to a
// panel key. The first held in table order wins - a polled GPIO device gives
// no per-key event stream, only the held-key bitmap.
struct Button {
    unsigned code; // evdev key code
    Key key;
};

// Caddx Ascent Gnd485 (the VRX): seven keys on one ADC ladder, each its own
// key - OK and Back are separate and act on the press, no tap/hold - LINK on a
// GPIO line, and a PWM beeper.
namespace gnd485 {
constexpr const char *compatible = ascent_board_facts(AscentBoard::Gnd485).compatible;
constexpr const char *adc_device = "/dev/i2c-3";
constexpr uint16_t adc_address = 0x54;
constexpr uint8_t adc_register = 0;
constexpr const char *gpio_label = "ar-gpio0";
constexpr unsigned link_offset = 2; // active low
constexpr const char *pwm_controller = "1000000.pwm";
constexpr unsigned pwm_channel = 0;
constexpr unsigned period_ns = 1000000, duty_ns = 200000;
struct Level {
    Key key;
    int mv;
};
constexpr Level levels[] = {{Key::Rec, 400}, {Key::Up, 800},    {Key::Left, 1000}, {Key::Right, 1200},
                            {Key::Ok, 1400}, {Key::Down, 1600}, {Key::Back, 1800}};
constexpr bool reports(Key key) {
    for (const auto &level : levels)
        if (level.key == key)
            return true;
    return false;
}
// The tap/hold key is not this board's: its OK and Back stay two keys.
static_assert(!reports(Key::OkBack) && reports(Key::Ok) && reports(Key::Back),
              "the Gnd485 has its own OK and Back keys, no tap/hold key");
inline Key decode(uint16_t word) {
    const int mv = ((word >> 4) & 255) * 3300 / 256;
    for (const auto &level : levels)
        if (mv >= level.mv - 89 && mv <= level.mv + 89)
            return level.key;
    return Key::None;
}
} // namespace gnd485

// Caddx Ascent Goggles CX10 (Gnd401): eight keys on one ADC ladder on
// I2C-1 (not the VRX's I2C-3), same 0x54 address and register 0. The
// 1800 mV key is MATCH (pairing): it is Link, never a normal key. ESC is
// 600 mV and maps to Back. There is no GPIO match key on this board
// (GPIO2 is VRX-only), so no LINK GPIO is opened. The beeper is the
// same first PWM controller as the Gnd485's, named in bsp/ascent.cpp
// and driven through BoxBeeper, so no PWM facts live here.
namespace gnd401 {
constexpr const char *compatible = ascent_board_facts(AscentBoard::Gnd401).compatible;
constexpr const char *adc_device = "/dev/i2c-1";
constexpr uint16_t adc_address = 0x54;
constexpr uint8_t adc_register = 0;
struct Level {
    Key key;
    int mv;
};
// Stock CX10 table (ar_ldy_gnd .rodata, ±89 mV window). Do not use the
// VRX table: its 1800 mV entry is Back and it has no 600 mV entry.
constexpr Level levels[] = {{Key::Rec, 400},  {Key::Back, 600}, {Key::Up, 800},   {Key::Left, 1000},
                            {Key::Right, 1200}, {Key::Ok, 1400},  {Key::Down, 1600}, {Key::Link, 1800}};
constexpr bool reports(Key key) {
    for (const auto &level : levels)
        if (level.key == key)
            return true;
    return false;
}
// The pairing key is Link (tap = pair, 8 s hold = upgrade, handled by
// the debouncer); there is no tap/hold OkBack key on this board.
static_assert(reports(Key::Link) && reports(Key::Back) && !reports(Key::OkBack),
              "the Gnd401 pairs on Link and escapes on Back, no tap/hold key");
inline Key decode(uint16_t word) {
    const int mv = ((word >> 4) & 255) * 3300 / 256;
    for (const auto &level : levels)
        if (mv >= level.mv - 89 && mv <= level.mv + 89)
            return level.key;
    return Key::None;
}
} // namespace gnd401

// Skyzone SteadyDigital: seven GPIO keys as one polled evdev device (fpvOS DT
// label). PAIR is this board's LINK. No beeper. The d-pad centre is hard to
// press without tilting the pad, so it is REC (occasional, and a hard press
// keeps it from starting by accident); the back key is OK on a tap and Back
// once held (with the menu closed, Back opens the gallery).
namespace steadydigital {
constexpr const char *compatible = ascent_board_facts(AscentBoard::SteadyDigital).compatible;
constexpr const char *keys_device = "steadydigital-keys";
// One key at a time: the first held in this order wins. PAIR comes first: a
// press that also pulls another line is still LINK; then the d-pad centre
// (REC), which a press tilts onto a direction.
constexpr Button buttons[] = {{KEY_WPS_BUTTON, Key::Link}, {KEY_ENTER, Key::Rec}, {KEY_UP, Key::Up},
                              {KEY_DOWN, Key::Down},       {KEY_LEFT, Key::Left}, {KEY_RIGHT, Key::Right},
                              {KEY_ESC, Key::OkBack}};
} // namespace steadydigital

// HGLRC Draco VRX: eight GPIO keys on GPIO48-55 as one polled evdev device
// (fpvOS DT label). The same Artosyn reference design and LT9611 bridge as the
// SteadyDigital's, so the same panel code path - but its own key layout: a
// dedicated RECORD key and distinct ENTER and BACK keys, so no d-pad-centre REC
// workaround and no tap/hold key. PAIR (CONNECT) is this board's LINK. No
// beeper.
namespace draco {
constexpr const char *compatible = ascent_board_facts(AscentBoard::Draco).compatible;
constexpr const char *keys_device = "draco-keys";
// One key at a time: the first held in this order wins. PAIR comes first: a
// press that also pulls another line is still LINK. ENTER, the d-pad's
// centre, comes ahead of the directions: a centre press that tilts onto one
// is still OK (as the SteadyDigital's centre key comes ahead of its own).
constexpr Button buttons[] = {{KEY_CONNECT, Key::Link}, {KEY_RECORD, Key::Rec}, {KEY_ENTER, Key::Ok},
                              {KEY_UP, Key::Up},        {KEY_DOWN, Key::Down},  {KEY_LEFT, Key::Left},
                              {KEY_RIGHT, Key::Right},  {KEY_BACK, Key::Back}};
constexpr bool reports(Key key) {
    for (const auto &button : buttons)
        if (button.key == key)
            return true;
    return false;
}
// The dedicated RECORD key is Rec, ENTER is Ok and BACK is Back: the board has
// separate keys for all three, so none of them needs the tap/hold behaviour.
static_assert(reports(Key::Rec) && reports(Key::Link) && reports(Key::Ok) && reports(Key::Back) &&
                  !reports(Key::OkBack),
              "the Draco has its own RECORD, ENTER and BACK keys, no tap/hold key");
} // namespace draco

inline bool direction(Key key) {
    return key == Key::Up || key == Key::Down || key == Key::Left || key == Key::Right;
}
inline const char *name(Key key) {
    switch (key) {
    case Key::Up:
        return "up";
    case Key::Down:
        return "down";
    case Key::Left:
        return "left";
    case Key::Right:
        return "right";
    case Key::Ok:
        return "enter";
    case Key::Back:
        return "back";
    case Key::Rec:
        return "rec";
    case Key::Link:
        return "link";
    case Key::Upgrade:
        return "upgrade";
    case Key::Screen:
        return "screen";
    default:
        return "none";
    }
}
} // namespace bsp::ascent_panel
