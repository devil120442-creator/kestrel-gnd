#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "ui/hud_place.hpp"

// The canopy's design, in one place for both of its renderers: the VRX Pro's
// GLES OSD (hud/hud_canopy.cpp) and the native Ascent's software HUD both read
// these, so the two cannot drift apart. Coordinates are the original 1200x620
// canopy mockup.
namespace canopy {
// How far past the screen edge the frame is drawn. The dynamic HUD translates
// the panels with the aircraft's accelerometer - about 0.025 frustum units per
// G, with spring overshoot on top - so a rail that begins exactly at the edge
// swings its own end into view on a hard manoeuvre. Everything anchored to the
// edge starts out here instead, comfortably past anything the spring reaches.
constexpr float kBleed = 60.0f;
// In-plane slant. Everything in a panel - the wedge, the rules, the tracks and
// every line of type - shares this one angle, rising towards the centre of the
// screen. The mockup gave the frame and the content slightly different slopes
// (1.8 degrees on the wedge's top edge against 3.4 on the text), which reads
// as a mistake rather than as depth: a blade is one object, and the moment two
// of its edges disagree the eye stops seeing it as one.
constexpr float kSlantRad = 0.05934f;   // 3.4 degrees
// Mockup y (from the top of its 620px frame) -> frustum y.
// The panels sat 24 design px clear of the bottom edge. Half that reads
// better - they are anchored to the frame, and a wide margin under them
// makes them look like they are floating rather than sitting on it.
constexpr float kDrop = 12.0f;
// Text sizes, times the UI scale: the units the GLES OSD's canvas_->text() takes.
constexpr float kTextBig   = 0.185f;   // 46px headline
constexpr float kTextUnit  = 0.082f;   // 19-20px unit / secondary figure
constexpr float kTextSmall = 0.055f;   // 13px unit suffix
constexpr float kTextRow   = 0.058f;   // 13px detail rows
constexpr float kTextLabel = 0.040f;   // 9px track names
// The flight timer and the ARMED/DISARMED word share the top rail's gap.
// Sized between the headline voltage and the current beside it: the timer
// is one of the readings, not a caption on the frame, and at anything
// smaller it was not legible in flight.
constexpr float kTextState = 0.125f;   // between kTextBig and kTextUnit
constexpr int kFontPixels = 40, kTextCellHeight = 64, kTextBaseline = 48;
// Leaving CONNECTED: hold and mark. The panel drops to half quickly, then the
// rails pulse once and IDLE strikes in behind the pulse - the point being to
// mark the moment the numbers stopped being true, rather than to let them fade
// out and hope it is noticed. Losing the link is worth a beat of attention; the
// readings on screen are about to become history without changing value.
constexpr float kIdleBriUs   = 240000.0f;   // brightness falls to half
constexpr float kIdlePulseUs = 360000.0f;   // ...the rails pulse once
constexpr float kIdleMarkAt  = 440000.0f;   // ...IDLE strikes in behind it
constexpr float kIdleMarkUs  = 240000.0f;
constexpr float kIdleAllUs   = 800000.0f;
// Where the dimmed panel settles. Named because three separate things have to
// agree on it: the content, the rails, and the floor the pulse returns to.
constexpr float kIdleFloor   = 0.5f;
// Link acquired. Not ambient motion - it marks the moment the radio finds the
// aircraft, which is a moment you are already watching for. The phases run
// outboard to inboard, the direction the perspective recedes, so the panel
// reads as arriving from off-screen rather than fading up where it already is.
constexpr float kLinkRuleUs  = 120000.0f;   // rules run in from the edges
constexpr float kLinkShadeUs = 260000.0f;   // ...then the ground fades up
constexpr float kLinkAllUs   = 420000.0f;   // ...then the blocks sweep in

// Whether an aircraft is there, for the panels (link_visual's `connected`),
// on every receiver: evidence from any of three sources - the radio linked in
// the last 3 s, pictures arriving, its flight controller heard in the last
// 3 s - held through kLinkDropHoldUs of silence, so a link that blinks never
// leaves CONNECTED (hud/hud_strip.cpp says why the hold is on the way out).
constexpr uint64_t kAircraftEvidenceUs = 3000000;
constexpr uint64_t kLinkDropHoldUs = 1500000;
struct AircraftPresence {
    bool present = false;
    uint64_t down_us = 0;
    bool update(bool evidence, uint64_t now) {
        if (evidence) { down_us = 0; present = true; }
        else if (present) {
            if (!down_us) down_us = now;
            if (now - down_us >= kLinkDropHoldUs) present = false;
        }
        return present;
    }
};
// The wedge under each panel: its outline's x stops (mockup px from the edge),
// top and bottom at each, and the ground's alpha there. The last row's
// baseline is 584, so a floor at 612 left 28px of empty ground under it
// against 4px above the headline. Brought up to match, and the tip's apex
// follows the new mid-line.
constexpr float kWedgeX[]   = { -kBleed, 156.0f, 252.0f, 300.0f };
constexpr float kWedgeTop[] = { 462.0f, 462.0f, 462.0f, 526.0f };
constexpr float kWedgeBot[] = { 590.0f, 590.0f, 590.0f, 526.0f };
constexpr float kWedgeA[]   = {  0.66f,  0.34f,  0.11f,   0.0f };

// Where a mockup pixel lands in a panel's own space, before the panel yaw and
// the slant. Worked out in one place because the labels over the blades while
// a side is being picked (draw_canopy_pick) are drawn in it too.
struct CanopyFrame {
    float sd = 1.0f;          // the UI scale
    float UX = 0, U = 0;      // one mockup column, one mockup row
    float LX = 0, RX = 0;     // the screen edges
    float BY = 0;             // the bottom
    float MY(float y) const  { return BY + (620.0f - kDrop - y) * U; }
    float LXo(float x) const { return LX + x * UX; }    // inward from the left
    float RXo(float x) const { return RX - x * UX; }    // inward from the right
};

inline CanopyFrame canopy_frame(float frustum_w, float frustum_h, float overscan, float s, float depth) {
    CanopyFrame F;
    // Both wings are drawn through a matrix that rotates them 0.26 rad about
    // Y, which swings their outer edge towards the camera - so a vertex at the
    // frustum's half-width does NOT project to the screen edge, it projects
    // well past it. Solve for the model-space x that lands on the edge:
    //
    //   project(x) = x*cos0 * D / (D - x*sin0) = target
    //   =>      x  = target*D / (cos0*D + target*sin0)
    //
    // and take the magnification there, which every other dimension is divided
    // by so the panel is the size it was designed at once projected. The
    // magnification falls off inboard, which is the depth the layout wants:
    // elements shrink as they approach the centre rather than being dimmed.
    const float kTilt = 0.26f;
    const float ct = std::cos(kTilt), st = std::sin(kTilt);
    const float D  = depth;
    const float target_x = frustum_w - overscan;
    const float ex = target_x * D / (ct * D + target_x * st);
    const float mag = D / (D - st * ex);

    // One mockup pixel, mapped through the height so the panels keep the
    // design's proportions; a wider screen widens the gap between them, which
    // is the whole point of anchoring to the edges.
    //
    // The two axes are mapped differently, and deliberately.
    //
    // Vertically, one mockup pixel is 1/620 of the frame height and takes the
    // UI scale: bigger type needs proportionally more room between rows.
    //
    // Horizontally, one mockup pixel is 1/1200 of the frame WIDTH and ignores
    // the UI scale entirely. Two reasons. Mapping x through the height would
    // tie the composition to the aspect ratio, so the same layout would claim
    // more of a 16:9 frame than of the 1200x620 it was drawn on.
    //
    // UI Scaling scales the whole canopy, both axes alike: type, rows, and the
    // lengths of its tracks, graphs and grounds, anchored where it is (the
    // screen edges and the bottom). It used to take a third of the setting,
    // and only for rows and type, so the panels kept their size while the text
    // in them changed - at 0.5x the type sat small in full-length bars. Larger
    // settings widen the wings towards the centre in proportion (about 23% of
    // the width each at 1.0x, so 2.0x brings them close to meeting).
    F.sd = s;
    const float base = (frustum_h * 2.0f) / 620.0f;
    F.UX = ((frustum_w * 2.0f) / 1200.0f) * F.sd / mag;  // columns
    F.U  = (base * F.sd) / mag;                          // rows
    F.LX = -ex;                                   // left screen edge
    F.RX =  ex;                                   // right screen edge
    F.BY = (-frustum_h + overscan) / mag;    // bottom
    return F;
}

struct Point { float x, y; };

// Project the same slant/yaw as OSD::draw_canopy_hud on the CPU. Used for
// host asset baking and dynamic software gauge positions, not video rendering.
// s is the UI scale, as canopy_frame takes it: the slant pivots where the
// scaled frame puts it, as on the GLES OSD (slant_mvp).
// slant: the canopy's own 3.4 degrees about its pivot (hud_canopy.cpp
// slant_mvp); ARENA's panels have only the wing's yaw (hud_arena.cpp).
// place: where the HUD sits (ui/hud_place.hpp). A wing is moved whole, on
// the screen, after its perspective: in from its side by that side's inset
// and up by the bottom's, so it is the same picture, moved (place_shift). The
// VRX Pro's wings take the same move in their matrices (hud/osd_frame.cpp
// frame_wings: a translation after the projection).
inline Point place_shift(int width, int height, bool left, const hud_place::Edges& place) {
    return {left ? width * place.left : -width * place.right, -height * place.bottom};
}
inline Point project_world(int width, int height, bool left, float x, float y, float s = 1, bool slant = true,
                           const hud_place::Edges& place = {}) {
    constexpr float depth = 3.2f;
    const float fh = std::tan(0.785f / 2) * depth;
    const float fw = fh * width / height;
    const auto f = canopy_frame(fw, fh, 0.02f, s, depth);
    const float px = left ? f.LXo(56) : f.RXo(56), py = f.MY(502);
    const float angle = !slant ? 0.0f : left ? kSlantRad : -kSlantRad;
    const float dx = x - px, dy = y - py;
    const float sx = px + dx * std::cos(angle) - dy * std::sin(angle);
    const float sy = py + dx * std::sin(angle) + dy * std::cos(angle);
    const float yaw = left ? 0.26f : -0.26f;
    const float mag = depth / (depth + sx * std::sin(yaw));
    const Point shift = place_shift(width, height, left, place);
    return {width * (0.5f + sx * std::cos(yaw) * mag / (2 * fw)) + shift.x,
            height * (0.5f - sy * mag / (2 * fh)) + shift.y};
}

// How much nearer than the screen plane a panel point is, as the
// perspective magnifies it (project_world's mag): a lift of the whole wing in
// the world (the VRX Pro's pick lift, hud/osd_frame.cpp) moves that point
// this many times the lift at the screen plane.
inline float project_gain(int width, int height, bool left, float x, float y, float s = 1) {
    constexpr float depth = 3.2f;
    const float fh = std::tan(0.785f / 2) * depth;
    const auto f = canopy_frame(fh * width / height, fh, 0.02f, s, depth);
    const float wx = left ? f.LXo(x) : f.RXo(x), wy = f.MY(y);
    const float px = left ? f.LXo(56) : f.RXo(56), py = f.MY(502);
    const float angle = left ? kSlantRad : -kSlantRad;
    const float sx = px + (wx - px) * std::cos(angle) - (wy - py) * std::sin(angle);
    const float yaw = left ? 0.26f : -0.26f;
    return depth / (depth + sx * std::sin(yaw));
}

inline CanopyFrame screen_frame(int width, int height, float s = 1) {
    const float fh = std::tan(0.785f / 2) * 3.2f;
    return canopy_frame(fh * width / height, fh, 0.02f, s, 3.2f);
}
inline Point project(int width, int height, bool left, float x, float y, float s = 1,
                     const hud_place::Edges& place = {}) {
    const auto f = screen_frame(width, height, s);
    return project_world(width, height, left, left ? f.LXo(x) : f.RXo(x), f.MY(y), s, true, place);
}

// Source texture corners TL, TR, BR, BL. Model-space x always grows to the
// right, even on the right wing: mirroring panel coordinates must not mirror
// the glyphs. Matches OSD::draw_text/draw_icon, including its baseline padding.
inline std::array<Point, 4> text_quad(int width, int height, bool left, float x,
                                    float y, float scale, float bitmap_width,
                                    float advance, bool right_align, float s = 1, bool slant = true,
                                    const hud_place::Edges& place = {}) {
    const auto f = screen_frame(width, height, s);
    float wx = left ? f.LXo(x) : f.RXo(x);
    if (right_align) wx -= advance * scale / kTextCellHeight;
    const float wy = f.MY(y), w = bitmap_width * scale / kTextCellHeight;
    return {project_world(width, height, left, wx, wy + scale, s, slant, place),
            project_world(width, height, left, wx + w, wy + scale, s, slant, place),
            project_world(width, height, left, wx + w, wy, s, slant, place),
            project_world(width, height, left, wx, wy, s, slant, place)};
}

// The arm wipe: arming draws the accent along both blades' rules from the
// screen edge in, disarming takes it back from the tip out, over kArmWipeUs.
// Positions are design units along the frame (0 the screen edge, the rail
// ends at kFrameEnd); the rule is the accent where x < arm_front.
constexpr float kFrameEnd = 252.0f;
constexpr float kArmWipeUs = 900000.0f;
inline float arm_front(bool armed, float wipe) {
    wipe = wipe < 0 ? 0 : wipe > 1 ? 1 : wipe;
    const float span = kFrameEnd + kBleed;
    return armed ? -kBleed + span * wipe : kFrameEnd - span * wipe;
}
// The left blade's state word through the wipe: where the front has passed,
// the new state's word (ARMED, or DISARMED) in its colour; ahead of it, what
// the old one said, still in the old colour - so the accent takes the word
// over letter by letter, and the rule closes in behind the old letters as
// they go. Each word's visible part as fractions of its glyphs (from..to),
// for words of new_w and old_w starting at lx.
struct StateWipe { float new_from, new_to, old_from, old_to; };
inline StateWipe state_wipe(bool armed, float front, float lx, float new_w, float old_w) {
    auto at = [&](float w) { if (w <= 0) return 1.0f; const float f = (front - lx) / w; return f < 0 ? 0.0f : f > 1 ? 1.0f : f; };
    const float fn = at(new_w), fo = at(old_w);
    return armed ? StateWipe{0.0f, fn, fo, 1.0f} : StateWipe{fn, 1.0f, 0.0f, fo};
}

// REC beside it takes the accent the same way: the fraction of a word at x,
// w wide, that the front has passed (the rest stays white).
inline float rec_accent(float front, float x, float w) {
    if (w <= 0) return front > x ? 1.0f : 0.0f;
    const float f = (front - x) / w;
    return f < 0 ? 0.0f : f > 1 ? 1.0f : f;
}

// The readings both HUDs colour or word the same way.
//
// Temperatures (the VRX's and the VTX's) go amber, then red, the same on every
// theme, or it stops being a warning: a safety signal, not a hue that changes
// with taste. 0 none, 1 amber, 2 red.
constexpr float kTempWarnC = 70.0f, kTempHotC = 85.0f;
// The colours of those levels, the same on every theme (unlike a theme's own
// warn/crit, which the flight pack's warning wears): amber, then red. The
// temperatures, the receiver's supply, the VIDEO track and the screen edge.
constexpr float kAlertAmber[3] = {1.0f, 0.72f, 0.15f}, kAlertRed[3] = {1.0f, 0.30f, 0.25f};
// The state word at rest (DISARMED, IDLE, STANDBY): a cool slate on every
// theme, the accent kept for ARMED.
constexpr float kRestRgb[3] = {0.663f, 0.706f, 0.741f};
// The tracks' segments: 20 on each, the VIDEO track's 12 (the range left, in
// twelfths: ui/link_warning.hpp).
constexpr int kTrackSegs = 20, kVideoTrackSegs = 12;
inline const float* alert_rgb(int alert, const float* normal) {
    return alert >= 2 ? kAlertRed : alert == 1 ? kAlertAmber : normal;
}
inline int temperature_alert(float c) { return c >= kTempHotC ? 2 : c >= kTempWarnC ? 1 : 0; }
// The air unit's heat protection (fpvOS kestrel-air: its camera off from 95 C
// while not armed, back below 87 C): from kVtxHeatWarnC a warning that it is
// near, and once it is off, why the picture went. The two words turn about
// every 1.2 s from the warning's start (since_us, kept by the caller with
// vtx_heat_since), VTX HOT first, as the battery warning's do; since_us 0:
// on the clock alone. nullptr: nothing to say.
// cuts_camera: the air unit would turn its camera off, an fpvOS one not
// armed; else (stock, or armed, when kestrel-air only caps its power) VTX HOT
// alone, steady. kVtxHeatWarnC sits below kestrel-air's sys_thermal_camera_c
// default (95); a lower setting there comes before this warning.
constexpr float kVtxHeatWarnC = 90.0f;
inline bool vtx_heat_on(bool linked, bool have_temp, float c, bool camera_off) {
    return linked && (camera_off || (have_temp && c >= kVtxHeatWarnC));
}
// When the warning began: 0 while there is none.
inline uint64_t vtx_heat_since(uint64_t since_us, bool on, uint64_t now_us) {
    return !on ? 0 : since_us ? since_us : now_us;
}
inline const char* vtx_heat_warning(bool have_temp, float c, bool camera_off, bool cuts_camera, uint64_t now_us,
                                    uint64_t since_us = 0) {
    const uint64_t t = since_us && now_us >= since_us ? now_us - since_us : now_us;
    const bool second = (t / 1200000ULL) % 2ULL == 1ULL;
    if (camera_off) return second ? "CAM OFF" : "VTX HOT";
    if (!have_temp || c < kVtxHeatWarnC) return nullptr;
    if (!cuts_camera) return "VTX HOT";
    return second ? "CAM OFF SOON" : "VTX HOT";
}
// The receiver's own supply. Per-cell so it reads the same on any pack: the
// ADC gives a raw pack voltage and the cell count is inferred from it (3S/4S/6S
// are what a barrel jack sees in practice) - from the highest it has held,
// kestrel_ui::supply_auto_cells, as a pack's voltage falls through these steps. Thresholds are the usual lithium
// ones - 3.5V/cell is "land soon", 3.3V is "now". Li-ion cells (18650, 21700)
// run lower before they are spent: 3.3V and 3.1V.
constexpr float kCellWarnV = 3.50f, kCellLowV = 3.30f;
constexpr float kLiIonCellWarnV = 3.30f, kLiIonCellLowV = 3.10f;
inline int supply_cells(float v) {
    if (v <= 0.0f)  return 0;
    if (v < 9.0f)   return 2;
    if (v < 13.0f)  return 3;
    if (v < 17.5f)  return 4;
    if (v < 21.5f)  return 5;
    return 6;
}
// 0 none, 1 amber, 2 red, by the volts per cell.
inline int cell_alert(float per_cell, bool li_ion = false) {
    const float warn = li_ion ? kLiIonCellWarnV : kCellWarnV, low = li_ion ? kLiIonCellLowV : kCellLowV;
    return per_cell <= low ? 2 : per_cell <= warn ? 1 : 0;
}
// The framerate is measured, so it lands on 59 as often as 60. Snapped to the
// nearest rate a camera actually sends when it is within a frame or two -
// "1080p59" reads as a fault where "1080p60" reads as a mode, and the
// difference between them is measurement noise. Half way between two (49), the
// faster: 50 is a mode here, 48 is not.
inline int snapped_fps(int fps) {
    static constexpr int kRates[] = { 24, 25, 30, 48, 50, 60, 90, 100, 120 };
    int best = fps, delta = 2;
    for (int r : kRates) if (std::abs(fps - r) <= delta) { delta = std::abs(fps - r); best = r; }
    return best;
}
// REC's dot on the ARM line, in design units: how wide it is, and how thick
// the ring it becomes while the stream is recorded as it comes.
inline constexpr float kRecDot = 8.4f, kRecRing = 1.9f;
// The recording's running time where the panel shows it.
inline int recording_label(char* out, size_t n, unsigned seconds) {
    return std::snprintf(out, n, "REC %u:%02u", seconds / 60, seconds % 60);
}
// The video link warning's screen-edge glow: it fades in fast and out slowly
// (a, 0..1, towards target), and breathes, amber and red alike, so it cannot
// be mistaken for a tint in the footage. dt is the time since the last frame, seconds. At rest
// (fully off or fully on) a HUD draws seldom, so that time is no measure of
// the fade: it starts with one animation frame, not a 100 ms jump.
constexpr float kEdgeInS = 0.15f, kEdgeOutS = 0.60f;
inline float edge_fade(float a, float target, float dt) {
    if (dt > 0.1f) dt = 0.1f;
    if ((a <= 0.001f || a >= 0.999f) && dt > 1.0f / 60.0f) dt = 1.0f / 60.0f;
    const float step = (target > a ? 1.0f / kEdgeInS : 1.0f / kEdgeOutS) * dt;
    return a < target ? std::min(target, a + step) : std::max(target, a - step);
}
// The canopy awake (the menu open) and a side being picked, as the VRX Pro
// moves them (hud/osd_frame.cpp): the picker's names fade in with the wake,
// the picked blade lifts a little and the other sinks, and both come back to
// rest when a side unfolds or the menu closes. Each value closes the gap to
// its target by 1 - e^(-dt/tau) a frame. A lift of 1 is kLiftHalfHeights of
// the frustum's half height: 3% of the screen's height.
constexpr float kWakeTau = 0.09f, kLiftTau = 0.08f;
constexpr float kLiftPicked = 1.0f, kLiftOther = -0.6f, kLiftHalfHeights = 0.06f;
inline float pick_lift_target(bool picking, bool picked) {
    return picking ? (picked ? kLiftPicked : kLiftOther) : 0.0f;
}
inline float ease_to(float v, float target, float tau, float dt) {
    v += (target - v) * (1.0f - std::exp(-dt / tau));
    return std::fabs(target - v) < 0.002f ? target : v;
}
// The glow's breathing, as a factor on its alpha: t is any microsecond clock.
// In steps of 1/kEdgePulseSteps (about 8 of 255 once scaled by the glow's
// strength, 3% of its brightness): the glow is a full-width strip each side,
// and a new brightness repaints and copies both on the AR9311, where it
// otherwise changed nearly every frame. Both engines share the steps, so the
// breath looks the same on each.
constexpr float kEdgePulseSteps = 24.0f;
inline float edge_pulse(uint64_t t_us) {
    const float v = 0.65f + 0.35f * (0.5f + 0.5f * std::sin((float)(t_us % 10000000ULL) / 1e6f * 7.54f));
    return std::floor(v * kEdgePulseSteps + 0.5f) / kEdgePulseSteps;
}
// The LVGL view re-reads the breath at most this often (30 Hz).
constexpr uint64_t kEdgePulseEveryUs = 33333;
// The breathing from when the warning began, so every warning starts at the
// same point of it, on every receiver; amber turning red (or back) carries
// on with no jump. at() each update with the live warning level (0 none,
// 1 amber, 2 red), whatever the glow shows.
struct EdgeBreath {
    int live = 0;
    uint64_t since = 0;
    float at(int level, uint64_t now) {
        if (level >= 1 && live < 1) since = now;
        live = level;
        return edge_pulse(now >= since ? now - since : 0);
    }
};

struct LinkVisual {
    bool visible = false, animating = false;
    float idle_dim = 1, rail_dim = 1, mark = 0;
    float rule = 1, shade = 1, block = 1;
};

// The link-acquired sweep and the link-loss dim/pulse/IDLE, as both HUDs
// draw them. Both entries into CONNECTED replay the same rebuild sweep: one
// gesture for "the link is back" is worth more than two that have to be told
// apart mid-flight. The state (previous, up, down) is the caller's: the GLES
// OSD keeps it in its members.
//   idle_dim   content and ground brightness, 1 -> kIdleFloor
//   rail_dim   the same, but with the pulse riding over it (one pulse,
//              returning to the floor it started from)
//   mark       IDLE fading in and the rail gap opening under it
//   rule/shade/block  the rebuild: rails run in from the edge, the ground
//              fades up behind them, then the blocks arrive
// animating: a phase is still running, and the caller must draw again.
inline LinkVisual link_visual(bool connected, uint64_t now, bool& previous,
                              uint64_t& up, uint64_t& down) {
    if (connected != previous) (connected ? up : down) = now;
    previous = connected;
    LinkVisual v;
    if (!up) return v;
    v.visible = true;
    if (!connected) {
        v.idle_dim = v.rail_dim = kIdleFloor;
        v.mark = 1;
        const float e = down && now >= down ? float(now - down) : kIdleAllUs;
        if (e < kIdleAllUs) {
            v.animating = true;
            v.idle_dim = 1 - (1 - kIdleFloor) * std::min(1.0f, e / kIdleBriUs);
            v.rail_dim = v.idle_dim;
            const float pt = (e - kIdleBriUs) / kIdlePulseUs;
            if (pt > 0 && pt < 1) v.rail_dim = kIdleFloor + (1 - kIdleFloor) * std::sin(pt * 3.14159265f);
            v.mark = std::clamp((e - kIdleMarkAt) / kIdleMarkUs, 0.0f, 1.0f);
        }
    } else down = 0;
    const float e = now >= up ? float(now - up) : 0;
    if (e < kLinkAllUs) {
        v.animating = true;
        v.rule = std::min(1.0f, e / kLinkRuleUs);
        v.shade = std::clamp((e - kLinkRuleUs) / (kLinkShadeUs - kLinkRuleUs), 0.0f, 1.0f);
        v.block = std::clamp((e - kLinkShadeUs) / (kLinkAllUs - kLinkShadeUs), 0.0f, 1.0f);
    }
    return v;
}
} // namespace canopy
