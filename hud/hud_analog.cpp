// The analog receiver's HUD: two wings at the sides of the screen, the
// signal on the left and the channel on the right. Everything on them is
// the ground's own - there is no air unit, and the flight's figures are in
// the picture already, Betaflight's OSD drawn into it by the camera. With
// VIDEO > Aspect Ratio 4:3 the wings sit in the bars beside the picture and cover
// none of it; with 16:9 or ZOOM, over its edges, on a shade.
//
// Each wing builds up from HD's icon to a gauge, the two the same height and
// centred at half the screen's height, split as the canopy is:
// Left: the goggles, the VRX's supply and temperature (coloured as the
// canopy's when low or hot), the antenna line, LOCK - how steadily the
// picture holds its sync. REC above it, as above the canopy's left rail.
// Right: the drone, the channel's frequency and name, its C/N, SIG.
// HUD > HUD Style WINGS (ANALOG's own; CANOPY is hud_canopy.cpp's
// draw_analog_canopy); the clock is the top strip's (HUD > Clock).
// Not over the idle screen, which says ANALOG itself, nor with the menu open.
#include "hud/osd_detail.hpp"
#include "ui/hud_theme.hpp"
#include "ui/canopy.hpp"
#include "ui/hud_battery.hpp"
#include "hud/vec_icons.hpp"
#include "system/gnd/analog_channels.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

void OSD::draw_analog_hud(Frame& f) {
    if (!analog_on() || analog_.mode != gnd::ANALOG_ON) return;
    if (analog_hud != kAnalogHudWings || menu_open || f.vs == VideoState::Background) return;

    const HudTheme& TT = hud_theme_current();
    const float fh = f.frustum_h, fw = f.frustum_w, u = osd_vars.ui_scale;
    // The column: the bar beside a 4:3 picture, or a fixed width over the
    // picture's edge when there is no bar.
    const bool bars = analog_.opt[gnd::kOptAspect] == 0 && fw > fh * 4.0f / 3.0f + 0.3f * fh;
    // DISPLAY > UI Scale scales the wings whole - their text, rows and the
    // bars' widths (cw) - not only the text, which then ran into itself.
    const float cw = 0.42f * fh * u;
    const float colw = bars ? fw - fh * 4.0f / 3.0f : cw;
    // The smallest text the size of the canopy's rows: at the canopy's labels'
    // size it did not read on the goggle's screen.
    const float lab = 0.060f * fh * u, mid = 0.066f * fh * u, big = 0.15f * fh * u;
    // Rows by their height in the wing, in the mockup's 360 (UI Scale
    // scaling them): each wing builds up from its icon to its gauge, the two
    // the same height, the wing's middle (64) at the screen's.
    // HUD Height moves the wings by the whole of it (a middle has no edge to
    // stop at); HUD Inset brings them in from the sides (ui/hud_place.hpp).
    const float lift = 2.0f * fh * f.placement.height / 100.0f;
    auto YB = [&](float d) { return lift + 2.0f * fh * (d - 64.0f) * u / 360.0f; };
    canvas_->set_transform(f.mvp_hud_c);
    // Everything against the screen's edge, a margin in: the left wing's
    // flush left, the right's flush right.
    const float m = 0.045f * fh * u;
    const float el = f.place.left + m, er = f.place.right - m;
    auto text_l = [&](const char* t, float y, float size, const float* c) {
        canvas_->text(t, el, y, size, false, c[0], c[1], c[2]);
    };
    auto text_r = [&](const char* t, float y, float size, const float* c) {
        canvas_->text(t, er, y, size, true, c[0], c[1], c[2]);
    };
    auto rect = [&](float x0, float y0, float x1, float y1, const float* c, float a) {
        canvas_->poly({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, a, c[0], c[1], c[2]);
    };
    // The rows, the same on both wings, from the bottom: each slot as tall as
    // the taller of its two items, the same gap between all of them - the
    // icons, a small line, a large one, a small one, the gauge, its name.
    const float kGap = 8.0f;
    const float kSlot[6] = {13.5f, 10.8f, 21.6f, 10.8f, 6.3f, 10.8f};
    float row[6], top = 0.0f;
    {
        float d = 6.0f;
        for (int i = 0; i < 6; i++) { row[i] = d; d += kSlot[i] + kGap; }
        top = d - kGap + 6.0f;
    }
    if (!bars) {   // a shade under each wing, over the picture, the two the same height
        static const float kShade[3] = {0.0f, 0.0f, 0.0f};
        rect(f.place.left, YB(0), f.place.left + colw, YB(top), kShade, 0.35f);
        rect(f.place.right - colw, YB(0), f.place.right, YB(top), kShade, 0.35f);
    }
    // A thin rule in the accent along each wing's bottom edge, its whole
    // width - the screen's edge to the wing's inner one: its foot, as the
    // canopy's bottom rail is the panels'.
    {
        const float th = 0.006f * fh * u;
        rect(f.place.left, YB(0), f.place.left + colw, YB(0) + th, TT.accent, 0.9f);
        rect(f.place.right - colw, YB(0), f.place.right, YB(0) + th, TT.accent, 0.9f);
    }
    // HD's icons, each at the foot of its wing.
    const float ih = 0.075f * fh * u;
    const int screen_px_h = (dev && dev->has_output()) ? (int)dev->mode().h : 1080;
    const int ipx = (int)lroundf(ih / (fh * 2.0f) * (float)screen_px_h);
    // Each fitted to the same box, as the canopy's (the goggles are wide, the
    // drone square: by height alone the goggles drew bigger), centred in it.
    const float iw = ih * 1.35f;
    auto icon = [&](VecIcon which, bool left, float y, const float* c) {
        float asp = 1.0f;
        const render::ImageId t = vec_icon_texture(*canvas_, which, ipx, &asp);
        if (!t) return;
        float h = ih, w = ih * asp;
        if (w > iw) { w = iw; h = iw / asp; }
        const float x = left ? el : er - iw;
        canvas_->icon(t, x + (iw - w) * 0.5f, y + (ih - h) * 0.5f, w, h, c[0], c[1], c[2]);
    };
    static const float kAmber[3] = {0.95f, 0.65f, 0.15f};
    static const float kRed[3] = {1.0f, 0.30f, 0.25f};
    static const float kRec[3] = {1.0f, 0.30f, 0.30f};
    auto alert_c = [&](int alert) { return alert >= 2 ? kRed : alert == 1 ? kAmber : TT.text; };
    char b[32];

    // LOCK and SIG: a run of equal blocks filling from the screen's edge -
    // the further it reaches, the higher the value.
    const float gw = cw * 0.80f, gh = 0.035f * fh * u;
    auto gauge = [&](bool left, float y, float filled, const float* c) {
        constexpr int kSegs = 12;
        const float pitch = gw / kSegs, bw = pitch * 10.0f / 13.0f;
        const int lit = std::clamp((int)(filled * kSegs + 0.5f), 0, kSegs);
        for (int i = 0; i < kSegs; i++) {
            const float bx = left ? el + i * pitch : er - i * pitch - bw;   // (from the screen's edge)
            rect(bx, y, bx + bw, y + gh, i < lit ? c : TT.quiet, i < lit ? 1.0f : 0.35f);
        }
    };

    // ---- left, from the bottom: the VRX, the antennas, LOCK ----
    icon(VecIcon::Goggles, true, YB(row[0]), TT.quiet);
    snprintf(b, sizeof b, "%.0fC", vrx_temp_cached_);
    text_l(b, YB(row[1]), lab, alert_c(canopy::temperature_alert(vrx_temp_cached_)));
    if (vrx_volts_cached_ > 0.5f) {   // (when the ADC has read one)
        const int n = kestrel_ui::supply_auto_cells(vrx_volts_cached_);
        snprintf(b, sizeof b, "%.1fV", vrx_volts_cached_);
        text_l(b, YB(row[2]), mid * 1.2f, alert_c(n ? canopy::cell_alert(vrx_volts_cached_ / (float)n) : 0));
    }
    if (analog_.ant_a_pct >= 0)   // the one in use, then A's share / B's
        snprintf(b, sizeof b, "ANT %c  %d/%d", analog_.antenna ? 'B' : 'A', analog_.ant_a_pct, 100 - analog_.ant_a_pct);
    else snprintf(b, sizeof b, "ANT %c", analog_.antenna ? 'B' : 'A');
    text_l(b, YB(row[3]), lab, TT.text);
    {
        // LOCK: how steadily the picture holds its sync - amber under half.
        const float* lc = !analog_.locked ? TT.quiet : analog_.steady_pct < 50 ? kAmber : TT.accent;
        gauge(true, YB(row[4]), analog_.steady_pct / 100.0f, lc);
        text_l("LOCK", YB(row[5]), lab, lc);
    }
    // REC above the left wing, as above the canopy's left rail (ALERTS > Recording SCREEN).
    if (DvrRecorder::instance().is_recording() && prefs_.rec_indicator && rec_started_us) {
        const unsigned secs = (unsigned)((get_time_us() - rec_started_us) / 1000000ULL);
        snprintf(b, sizeof b, "%u:%02u", secs / 60, secs % 60);
        const float d = mid * 0.7f, y = YB(top + kGap);
        rect(el, y, el + d, y + d, kRec, 1.0f);
        canvas_->text(b, el + d + mid * 0.4f, y, mid, false, kRec[0], kRec[1], kRec[2]);
    }

    // ---- right, from the bottom: the channel, the C/N, SIG ----
    icon(VecIcon::Drone, false, YB(row[0]), TT.quiet);
    int bnd = 0, ch = 0;
    if (gnd::find_analog_channel(analog_.freq_mhz, bnd, ch)) {
        snprintf(b, sizeof b, "%d MHz", analog_.freq_mhz);
        text_r(b, YB(row[1]), lab, TT.text);
        snprintf(b, sizeof b, "%c%d", gnd::kAnalogBands[bnd].letter, ch + 1);
        text_r(b, YB(row[2]), big * 0.8f, TT.text);
    } else {
        text_r("MHz", YB(row[1]), lab, TT.text);
        snprintf(b, sizeof b, "%d", analog_.freq_mhz);
        text_r(b, YB(row[2]), big * 0.6f, TT.text);
    }
    {
        // SIG: the signal's quality (the C/N, 6 to 24 dB) - amber under a quarter.
        const float* sc = !analog_.locked ? TT.quiet : analog_.quality < 25 ? kAmber : TT.accent;
        if (analog_.locked) snprintf(b, sizeof b, "%.0f dB", analog_.cn_db);
        else snprintf(b, sizeof b, "NO SIGNAL");
        text_r(b, YB(row[3]), lab, sc);
        gauge(false, YB(row[4]), analog_.locked ? analog_.quality / 100.0f : 0.0f, sc);
        text_r("SIG", YB(row[5]), lab, sc);
    }
}
