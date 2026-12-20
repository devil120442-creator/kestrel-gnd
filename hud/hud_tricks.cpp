// The freestyle tricks over the picture (HUD > Trick Score): motion/tricks.hpp reads them from
// the air unit's camera IMU (or the flight controller's) and scores them; this draws them, and
// makes a show of it, more of one the bigger the trick:
//
//   the trick just landed      its name, a third of the way down, does the trick on its way in
//                              (a flip flips it over, a roll rolls it, a loop swings it round) and
//                              lands with sparks. By points: white; 150 or more lime and glowing;
//                              300 or more cyan, with a flash round the picture's edges; 900 or
//                              more amber on a stamp, with a shower of sparks and a shake. Its
//                              points pop in under it, then fly up into the combo
//   the score                  on a plate at the top, once the first trick of the flight lands
//   the combo                  under it: its multiplier in a ring that drains as the time to chain
//                              the next runs out (cyan, amber, red and blinking), its points beside
//                              it; three tricks in a row and it catches fire
//   a combo banked             its call-out, big (NICE!, SICK!, HUGE!, INSANE!), and its points;
//                              the score counts up, pulses and throws sparks
//   the flight's card          on disarming, a wide card that counts the flight's score up, pops
//                              NEW BEST and lists the rest; in the band at the top while
//                              Betaflight's own STATS page is up, so neither covers the other
//
// Every word has a dark outline all round and its glow a halo (px_text_fx), so it reads over sky
// and sun as over grass. The AR9311s draw a lighter edge (ui_lvgl/view_tricks.cpp, trick_text: three
// draws a word, as their CPU allows); the VRX Pro keeps the full one, which its GPU draws for
// nothing. In pixel space (osd_screen.cpp), inside the picture's rectangle, sized by its height
// and the UI scale. The look and its timings are the browser mock-ups it was worked out on.
#include "hud/osd_detail.hpp"

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int64_t kFar = 1LL << 40;             // "long ago"

float clamp01(float t) { return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; }
float ease_out(float t) { t = 1.0f - clamp01(t); return 1.0f - t * t * t; }
float ease_in_out(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f;
}
// A little past 1 and back: a word landing.
float ease_back(float t) {
    t = clamp01(t);
    const float c = 1.70158f, u = t - 1.0f;
    return 1.0f + (c + 1.0f) * u * u * u + c * u * u;
}

// The trick's timeline, ms from when it was read: the word does the trick for kEnterMs, lands at
// kLandMs (the burst), holds until kHoldMs, then its points fly up to the combo in kFlyMs.
constexpr int64_t kEnterMs = 480, kLandMs = 440, kHoldMs = 1150, kFlyMs = 300;
constexpr int64_t kArriveMs = kHoldMs + kFlyMs;
constexpr int64_t kCountUpMs = 700;        // the score counting up to a banked combo
constexpr int64_t kCardInMs = 250, kCardOutMs = 600;

// The time running out, at its end: the link edge's red.
const float kRed[3]   = { 1.00f, 0.30f, 0.25f };

// What a combo is called when it is banked, by how many tricks it had.
const char* const kCallout[6] = { "", "", "NICE!", "SICK!", "HUGE!", "INSANE!" };

// The word doing its trick, age ms after it was read: scaled (a flip shows its underside as a
// negative height, a spin its back as a negative width), turned, and moved, in 1080-line units.
struct Pose { float sx = 1, sy = 1, rot = 0, dx = 0, dy = 0; };

Pose trick_pose(const motion::Trick& t, float age) {
    const float e = ease_out(age / kEnterMs);
    const float dir = t.dir < 0 ? -1.0f : 1.0f;
    const float phi = (1.0f - e) * (float)std::max(1, t.turns) * 2.0f * kPi;   // still to turn
    Pose p;
    switch (t.kind) {
        case motion::TrickKind::kFlip:
            p.sy = std::cos(phi);
            p.dy = -14.0f * std::sin(phi) * dir;
            break;
        case motion::TrickKind::kRoll:
            p.rot = dir * phi;
            break;
        case motion::TrickKind::kYawSpin:
            p.sx = std::cos(phi);
            break;
        case motion::TrickKind::kInvertedYawSpin:
            p.sx = std::cos(phi);
            p.rot = (1.0f - e) * kPi;            // and righting itself
            break;
        case motion::TrickKind::kPowerLoop: {
            const float r = 70.0f;               // round a loop, nose first
            p.dx = r * std::sin(phi) * dir;
            p.dy = -r * (1.0f - std::cos(phi));
            p.rot = -phi * dir;
            break;
        }
        case motion::TrickKind::kBarrelRoll: {
            p.rot = dir * phi;                   // rolling round a shrinking circle
            const float r = 40.0f * (1.0f - e);
            p.dx = r * std::cos(phi);
            p.dy = r * std::sin(phi);
            break;
        }
        case motion::TrickKind::kTrippySpin:
            p.sx = std::cos(phi);
            p.rot = (1.0f - e) * 2.0f * kPi * dir;
            break;
        case motion::TrickKind::kSplitS:
        case motion::TrickKind::kHalfMatty:
        case motion::TrickKind::kImmelmann:
            p.rot = (1.0f - e) * kPi * dir;      // half a roll, half a flip
            p.sy = std::cos((1.0f - e) * kPi);
            break;
        case motion::TrickKind::kOrbit: {
            const float r = 50.0f * (1.0f - e);  // circling in, flat
            p.dx = r * std::sin(phi) * dir;
            p.dy = -r * 0.35f * std::cos(phi);
            break;
        }
        case motion::TrickKind::kSideFlip:
            p.sx = std::cos(phi);                // turning flat, on its side
            p.rot = 0.5f * kPi * (1.0f - e) * dir;
            break;
    }
    // Growing in past its size and back, and a punch as it lands.
    const float grow = 0.55f + 0.45f * ease_back(age / 420.0f);
    const float punch = 1.0f + 0.12f * std::max(0.0f, 1.0f - std::fabs(age - kLandMs - 40.0f) / 140.0f);
    p.sx *= grow * punch;
    p.sy *= grow * punch;
    return p;
}

}  // namespace

float OSD::px_number(int v, const char* prefix, float x, float baseline, float font_px, int align,
                     const float* c, float a) {
    char raw[16], txt[24];
    snprintf(raw, sizeof(raw), "%d", v < 0 ? 0 : v);
    const int n = (int)strlen(raw);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (i > 0 && (n - i) % 3 == 0) txt[k++] = ',';
        txt[k++] = raw[i];
    }
    txt[k] = 0;
    const float dw = px_text_w("0", font_px), cw = px_text_w(",", font_px);
    const float pw = prefix ? px_text_w(prefix, font_px) : 0.0f;
    float w = pw;
    for (int i = 0; i < k; i++) w += txt[i] == ',' ? cw : dw;
    float cx = align == 1 ? x - w * 0.5f : align == 2 ? x - w : x;
    if (prefix) {
        px_text(prefix, cx, baseline, font_px, 0, c, a);
        cx += pw;
    }
    for (int i = 0; i < k; i++) {
        const char s[2] = { txt[i], 0 };
        if (txt[i] == ',') { px_text(s, cx, baseline, font_px, 0, c, a); cx += cw; }
        else               { px_text(s, cx + dw * 0.5f, baseline, font_px, 1, c, a); cx += dw; }
    }
    return w;
}

namespace {
const float kLime[3] = { 0.70f, 1.00f, 0.00f };
const float kCyan[3] = { 0.00f, 0.90f, 1.00f };
const float kGold[3] = { 1.00f, 0.69f, 0.13f };
const float kWhite[3] = { 1.0f, 1.0f, 1.0f };
const float kInk[3] = { 0.02f, 0.06f, 0.09f };

// A trick's tier, by its points: how much of a show it gets.
int tier_of(int points) { return points >= 900 ? 3 : points >= 300 ? 2 : points >= 150 ? 1 : 0; }
const float* tier_colour(int t) { return t >= 3 ? kGold : t == 2 ? kCyan : t == 1 ? kLime : kWhite; }

// A number with thousands commas.
void commas(int v, char* out, size_t cap) {
    char raw[16];
    snprintf(raw, sizeof(raw), "%d", v < 0 ? 0 : v);
    const int n = (int)strlen(raw);
    size_t k = 0;
    for (int i = 0; i < n && k + 2 < cap; i++) {
        if (i > 0 && (n - i) % 3 == 0) out[k++] = ',';
        out[k++] = raw[i];
    }
    out[k] = 0;
}

// Cheap repeatable noise, for sparks and shakes: no state, the same for the same seed.
float noise(uint32_t s) {
    s ^= s >> 16; s *= 0x7feb352dU; s ^= s >> 15; s *= 0x846ca68bU; s ^= s >> 16;
    return (s & 0xffffff) / 16777216.0f;
}
}  // namespace

void OSD::draw_tricks(Frame& f) {
    const uint64_t now_us = get_time_us();
    const float dt = fx_us_ ? std::min(0.05f, (now_us - fx_us_) * 1e-6f) : 0.0f;
    fx_us_ = now_us;
    if (kestrel_ui::trick_score::mode() == motion::Tricks::kOff || f.is_menu_open || f.menu_moving || !hud_connected_) {
        fx_sparks_.clear();
        return;
    }
    const int64_t now = (int64_t)get_time_ms();
    const motion::TrickView v = motion::Tricks::get().view(now);
    if (!v.on) return;
    const int64_t age = v.have_last ? now - v.last_ms : kFar;
    const bool popup = v.have_last && age < kArriveMs;
    const bool scoring = v.flying && (v.tricks > 0 || v.combo_n > 0);
    if (!popup && !scoring && !v.summary && fx_sparks_.empty()) return;

    int pic_x, pic_y, pic_w, pic_h;
    if (dev) dev->picture_rect(f.screen_w, f.screen_h, pic_x, pic_y, pic_w, pic_h);
    else { pic_x = 0; pic_y = 0; pic_w = f.screen_w; pic_h = f.screen_h; }
    const int W = f.screen_w, H = f.screen_h;
    const float top = (float)(H - pic_y - pic_h), left_x = (float)pic_x;
    const float cx = pic_x + pic_w * 0.5f;
    const float u = pic_h / 1080.0f * f.s;
    const HudTheme& th = hud_theme_current();
    bool animating = !fx_sparks_.empty();

    auto xf = [&](float x, float y, float sx, float sy, float rot) { px_begin_xf(W, H, px_about(x, y, sx, sy, rot), 1.0f); };
    auto begin = [&] { px_begin_xf(W, H, PxXf(), 1.0f); };
    // Sparks out of (x, y): n of them, flying out and falling, streaks of colour c.
    auto burst = [&](float x, float y, int n, const float* c, float speed, float life, float size, uint32_t seed) {
        for (int i = 0; i < n; i++) {
            const float an = noise(seed + i * 3) * 2.0f * kPi, sp = speed * (0.35f + 0.65f * noise(seed + i * 3 + 1));
            TrickSpark k = { x, y, std::cos(an) * sp, std::sin(an) * sp * 0.7f - 150.0f * u, 0.0f, life,
                             size * (0.6f + 0.8f * noise(seed + i * 3 + 2)), { c[0], c[1], c[2] }, 0 };
            fx_sparks_.push_back(k);
        }
    };

    // ---- the plan: where things sit (1080-line units under the picture's top) ----
    const float score_y = top + 92.0f * u;           // the score plate's middle
    const float ring_x = cx - 92.0f * u, ring_y = top + 188.0f * u, ring_r = 40.0f * u;
    const float pop_y = top + pic_h * 0.30f;         // the trick's word
    char buf[64];

    // The newest trick's points are on their way to the combo until kArriveMs.
    const bool in_combo = v.have_last && v.combo_n > 0 && v.last_ms == v.combo_until_ms - motion::TrickScore::kComboMs;
    const bool on_way = in_combo && age < kArriveMs;
    const int shown_n = on_way ? v.combo_n - 1 : v.combo_n;
    const int shown_p = on_way ? v.combo_points - v.last.points : v.combo_points;
    const int64_t arrived = in_combo ? age - kArriveMs : kFar;
    const int64_t bq = v.banked_ms ? now - v.banked_ms : kFar;      // since a combo was banked

    // ---- events: sparks fired once each ----
    const int tier = v.have_last ? tier_of(v.last.points) : 0;
    if (v.have_last && age >= kLandMs && age < kHoldMs && fx_trick_ms_ != v.last_ms) {
        fx_trick_ms_ = v.last_ms;
        static const int kSparks[4] = { 14, 26, 44, 90 };
        burst(cx, pop_y - 20.0f * u, kSparks[tier], tier_colour(tier), (700.0f + 300.0f * tier) * u, 0.9f,
              (4.0f + tier) * u, (uint32_t)v.last_ms);
    }
    if (v.banked_n >= 2 && bq < 500 && fx_bank_ms_ != v.banked_ms) {
        fx_bank_ms_ = v.banked_ms;
        burst(cx, score_y, 70, kLime, 900.0f * u, 1.1f, 5.0f * u, (uint32_t)v.banked_ms);
    }

    // ---- the edge flash: 300 points and more, and a bank ----
    {
        float fa = 0.0f;
        const float* fc = kCyan;
        if (v.have_last && tier >= 2 && age >= kLandMs) {
            fa = (0.55f + 0.2f * (tier - 2)) * std::exp(-(age - kLandMs) / 300.0f);
            fc = tier_colour(tier);
        }
        if (v.banked_n >= 2 && bq < 1200) {
            const float b = 0.4f * std::exp(-bq / 300.0f);
            if (b > fa) { fa = b; fc = kLime; }
        }
        if (fa > 0.01f) {
            begin();
            px_edge_glow(left_x, top, (float)pic_w, (float)pic_h, pic_h * 0.22f, fc, fa);
            animating = true;
        }
    }

    // ---- the score and the combo ----
    if (scoring) {
        int shown = v.score;
        float glow = 0.0f;
        if (bq < kCountUpMs + 350) {
            const float t = ease_out((float)(bq - 350) / kCountUpMs);
            shown = v.score_before + (int)lroundf((v.score - v.score_before) * t);
            glow = 1.0f - clamp01((float)(bq - 350 - kCountUpMs) / 400.0f);
            animating = true;
        }
        const float pulse = 1.0f + 0.18f * std::max(0.0f, 1.0f - std::fabs((float)bq - 500.0f) / 350.0f);
        xf(cx, score_y, pulse, pulse, 0.0f);
        const float pw = 340.0f * u, ph = 84.0f * u;
        px_fill(cx - pw / 2, score_y - ph / 2 - 10.0f * u, pw, ph, th.ground, 0.62f);
        px_frame(cx - pw / 2, score_y - ph / 2 - 10.0f * u, pw, ph, std::max(1.0f, 2.0f * u), th.data, 0.35f);
        px_text("SCORE", cx - pw / 2 + 20.0f * u, score_y + 2.0f * u, 20.0f * u, 0, th.quiet, 0.95f);
        commas(shown, buf, sizeof(buf));
        px_text_fx(buf, cx + pw / 2 - 20.0f * u, score_y + 16.0f * u, 58.0f * u, 2, kWhite, 1.0f, kLime, glow);

        // The combo: the multiplier in its ring of time left, its points beside it.
        if (shown_n >= 1 && v.combo_until_ms > now) {
            const float left = clamp01((float)(v.combo_until_ms - now) / motion::TrickScore::kComboMs);
            const float* rc = left > 0.55f ? kCyan : left > 0.25f ? kGold : kRed;
            const float blink = left < 0.25f ? (std::sin(now / 1000.0f * 2.0f * kPi * 5.0f) > 0.0f ? 1.0f : 0.35f) : 1.0f;
            begin();
            px_glow(ring_x, ring_y, ring_r + 14.0f * u, th.ground, 0.8f);
            px_arc(ring_x, ring_y, ring_r, 8.0f * u, 0.0f, 2.0f * kPi, kWhite, 0.12f);
            px_arc(ring_x, ring_y, ring_r, 14.0f * u, -kPi / 2, -kPi / 2 + left * 2.0f * kPi, rc, 0.25f * blink);
            px_arc(ring_x, ring_y, ring_r, 8.0f * u, -kPi / 2, -kPi / 2 + left * 2.0f * kPi, rc, blink);
            const float q = arrived / 260.0f;
            const float pop = arrived >= 0 && arrived < 260 ? 1.0f + 0.35f * (1.0f - q) : 1.0f;
            snprintf(buf, sizeof(buf), "x%d", motion::TrickScore::mult(std::max(1, shown_n)));
            xf(ring_x, ring_y, pop, pop, 0.0f);
            px_text_fx(buf, ring_x, ring_y + 13.0f * u, 38.0f * u, 1, kWhite, 1.0f, rc, 0.9f);
            const float bump = arrived >= 0 && arrived < 250 ? 1.0f + 0.25f * (1.0f - arrived / 250.0f) : 1.0f;
            begin();
            px_text_fx("COMBO", ring_x + 72.0f * u, ring_y - 26.0f * u, 18.0f * u, 0, th.quiet, 1.0f);
            commas(shown_p, buf, sizeof(buf));
            xf(ring_x + 72.0f * u, ring_y + 2.0f * u, bump, bump, 0.0f);
            const float pw2 = px_text_fx(buf, ring_x + 72.0f * u, ring_y + 18.0f * u, 46.0f * u, 0, kWhite, 1.0f);
            // On fire: three in a row.
            if (shown_n >= 3) {
                begin();
                const float fl = 0.6f + 0.4f * std::sin(now / 1000.0f * 10.0f);
                px_text_fx("ON FIRE", ring_x + 72.0f * u + pw2 + 30.0f * u, ring_y + 14.0f * u, 24.0f * u, 0, kGold, fl,
                           kGold, 0.8f);
                if (now - fx_ember_ms_ > 45) {
                    fx_ember_ms_ = now;
                    const float an = kPi * (0.15f + 0.7f * noise((uint32_t)now));
                    const float side = noise((uint32_t)now + 7) < 0.5f ? -1.0f : 1.0f;
                    TrickSpark k = { ring_x + std::cos(an) * (ring_r + 6.0f * u) * side, ring_y + 20.0f * u,
                                     (noise((uint32_t)now + 3) - 0.5f) * 30.0f * u, (-50.0f - 50.0f * noise((uint32_t)now + 5)) * u,
                                     0.0f, 0.5f, (9.0f + 8.0f * noise((uint32_t)now + 9)) * u, { 1.0f, 0.55f, 0.15f }, 1 };
                    fx_sparks_.push_back(k);
                }
            }
            animating = true;
        }
        // A combo banked: its call-out, big, and what it was worth.
        if (v.banked_n >= 2 && bq < 2200) {
            const float s = ease_back(bq / 350.0f), a = clamp01(bq / 80.0f) * clamp01((2200.0f - bq) / 400.0f);
            xf(cx, pop_y, s, s, -0.05f);
            px_text_fx(kCallout[motion::TrickScore::mult(v.banked_n)], cx, pop_y + 20.0f * u, 120.0f * u, 1, kLime, a,
                       kLime, 1.0f);
            char pts[24];
            commas(v.banked_points, pts, sizeof(pts));
            snprintf(buf, sizeof(buf), "x%d  -  %s", motion::TrickScore::mult(v.banked_n), pts);
            px_text_fx(buf, cx, pop_y + 86.0f * u, 40.0f * u, 1, kWhite, a);
            animating = true;
        }
    }

    // ---- the trick just landed ----
    if (popup && !(v.banked_n >= 2 && bq < 2200 && bq <= age)) {
        const Pose p = trick_pose(v.last, (float)age);
        const float out = clamp01((float)(age - kHoldMs) / kFlyMs);
        const float a = clamp01(age / 120.0f) * (1.0f - ease_out(out));
        // The shake: a 900 lands hard.
        float sx = 0.0f, sy = 0.0f;
        if (tier >= 3 && age >= kLandMs && age < kLandMs + 450) {
            const float k = 1.0f - (age - kLandMs) / 450.0f;
            sx = (noise((uint32_t)now) - 0.5f) * 18.0f * u * k;
            sy = (noise((uint32_t)now + 1) - 0.5f) * 12.0f * u * k;
        }
        const float y = pop_y + p.dy * u - 10.0f * u * ease_out(out) + sy, x = cx + p.dx * u + sx;
        static const float kPx[4] = { 70.0f, 70.0f, 80.0f, 92.0f };
        const float name_px = kPx[tier] * u;
        const float* col = tier_colour(tier);
        if (tier >= 3) {   // the stamp, behind the word
            const float nw = px_text_w(v.last.name, name_px);
            const float sw = nw + 120.0f * u, sh = 132.0f * u, ss = ease_back(age / 380.0f);
            xf(x, y - 20.0f * u, ss, ss, -0.04f);
            px_fill(x - sw / 2, y - 20.0f * u - sh / 2, sw, sh, kGold, 0.18f * a);
            px_frame(x - sw / 2 - 6.0f * u, y - 20.0f * u - sh / 2 - 6.0f * u, sw + 12.0f * u, sh + 12.0f * u, 10.0f * u, kGold, 0.12f * a);
            px_frame(x - sw / 2, y - 20.0f * u - sh / 2, sw, sh, 5.0f * u, kGold, 0.95f * a);
        }
        const float sc = 1.0f + 0.12f * ease_out(out);
        xf(x, y - 20.0f * u, p.sx * sc, p.sy * sc, p.rot + (tier >= 3 ? -0.04f : 0.0f));
        static const float kGlow[4] = { 0.0f, 0.6f, 0.85f, 1.0f };
        px_text_fx(v.last.name, x, y, name_px, 1, col, a, col, kGlow[tier]);
        // Its points: popping in as it lands, then flying up to the combo's points.
        if (age >= kLandMs - 20) {
            const float pa = (float)(age - (kLandMs - 20));
            const float pop = 0.6f + 0.4f * ease_back(pa / 260.0f), fq = ease_in_out(out);
            const float tx = ring_x + 72.0f * u + 40.0f * u, ty = ring_y + 18.0f * u;
            const float px0 = cx, py0 = y + 64.0f * u;
            const float px1 = px0 + (tx - px0) * fq, py1 = py0 + (ty - py0) * fq - std::sin(fq * kPi) * 80.0f * u;
            const float ps = pop * (1.0f - 0.35f * fq);
            const float pal = clamp01(pa / 100.0f) * (out < 0.85f ? 1.0f : 1.0f - (out - 0.85f) / 0.15f);
            snprintf(buf, sizeof(buf), "+%d", v.last.points);
            xf(px1, py1 - 14.0f * u, ps, ps, 0.0f);
            px_text_fx(buf, px1, py1, 40.0f * u, 1, kLime, pal, kLime, 0.7f);
        }
        animating = true;
    }

    // ---- the flight's card: wide, at the top while Betaflight's STATS page is up ----
    if (v.summary) {
        const int64_t ca = now - v.summary_ms;
        const float a = clamp01((float)ca / kCardInMs) * clamp01((float)(motion::Tricks::kSummaryMs - ca) / kCardOutMs);
        const float s = ease_back(ca / 450.0f);
        const float cw = 1180.0f * u, ch = 150.0f * u;
        const float x0 = cx - cw / 2;
        const float y0 = msp_osd.stats_page() ? top + 34.0f * u : top + pic_h * 0.30f - ch / 2;
        const PxXf card = px_about(cx, y0 + ch / 2, s, s, 0.0f);
        px_begin_xf(W, H, card, 1.0f);
        px_fill(x0, y0, cw, ch, th.ground, 0.82f * a);
        px_frame(x0, y0, cw, ch, std::max(1.0f, 3.0f * u), kLime, 0.55f * a);
        px_fill(x0 + 20.0f * u, y0, cw - 40.0f * u, 4.0f * u, kLime, a);
        px_text("FLIGHT", x0 + 40.0f * u, y0 + 58.0f * u, 22.0f * u, 0, th.quiet, a);
        const int counted = (int)lroundf(v.ended.score * ease_out((ca - 300) / 1100.0f));
        commas(counted, buf, sizeof(buf));
        const float done = clamp01((ca - 1400) / 300.0f);
        px_text_fx(buf, x0 + 40.0f * u, y0 + 128.0f * u, 74.0f * u, 0, kWhite, a, kLime, v.ended.new_best ? done : 0.0f);
        if (v.ended.new_best && ca >= 1450) {
            if (fx_best_ms_ != v.summary_ms) {
                fx_best_ms_ = v.summary_ms;
                burst(x0 + 414.0f * u, y0 + 100.0f * u, 60, kLime, 800.0f * u, 1.0f, 5.0f * u, (uint32_t)v.summary_ms);
            }
            const float b = ease_back((ca - 1450) / 300.0f) * (1.0f + 0.05f * std::sin(ca / 1000.0f * 6.0f));
            px_begin_xf(W, H, px_mul(card, px_about(x0 + 414.0f * u, y0 + 98.0f * u, b, b, 0.0f)), 1.0f);
            px_fill(x0 + 330.0f * u, y0 + 76.0f * u, 168.0f * u, 46.0f * u, kLime, a);
            px_text("NEW BEST", x0 + 414.0f * u, y0 + 108.0f * u, 24.0f * u, 1, kInk, a);
            px_begin_xf(W, H, card, 1.0f);
        } else if (!v.ended.new_best && v.best > 0) {
            commas(v.best, buf, sizeof(buf));
            char best[80];
            snprintf(best, sizeof(best), "BEST %s", buf);
            px_text(best, x0 + 340.0f * u, y0 + 110.0f * u, 22.0f * u, 0, th.quiet, a * clamp01((ca - 1300) / 200.0f));
        }
        // The figures, one after the other.
        const float fa1 = clamp01((ca - 600) / 300.0f), fa2 = clamp01((ca - 820) / 300.0f), fa3 = clamp01((ca - 1040) / 300.0f);
        const float fx = x0 + 560.0f * u;
        px_text("TRICKS", fx, y0 + 62.0f * u, 19.0f * u, 0, th.quiet, a * fa1);
        snprintf(buf, sizeof(buf), "%d", v.ended.tricks);
        px_text_fx(buf, fx, y0 + 108.0f * u, 34.0f * u, 0, kWhite, a * fa1);
        px_text("BEST COMBO", fx + 150.0f * u, y0 + 62.0f * u, 19.0f * u, 0, th.quiet, a * fa2);
        if (v.ended.best_combo > 0) commas(v.ended.best_combo, buf, sizeof(buf)); else snprintf(buf, sizeof(buf), "-");
        px_text_fx(buf, fx + 150.0f * u, y0 + 108.0f * u, 34.0f * u, 0, kWhite, a * fa2);
        if (v.ended.best_trick[0]) {
            px_text("BEST TRICK", fx + 380.0f * u, y0 + 62.0f * u, 19.0f * u, 0, th.quiet, a * fa3);
            px_text_fx(v.ended.best_trick, fx + 380.0f * u, y0 + 108.0f * u, 30.0f * u, 0, kGold, a * fa3);
        }
        if (ca < 1900 || v.ended.new_best || motion::Tricks::kSummaryMs - ca < kCardOutMs) animating = true;
    }

    // ---- sparks and embers: moved, then drawn, over everything ----
    if (!fx_sparks_.empty()) {
        begin();
        std::vector<TrickSpark> keep;
        keep.reserve(fx_sparks_.size());
        for (TrickSpark k : fx_sparks_) {
            k.age += dt;
            if (k.age >= k.life) continue;
            const float fl = 1.0f - k.age / k.life;
            if (k.kind == 0) {
                k.vx *= 1.0f - 2.6f * dt;
                k.vy = k.vy * (1.0f - 2.6f * dt) + 900.0f * u * dt;
                k.x += k.vx * dt;
                k.y += k.vy * dt;
                px_line(k.x, k.y, k.x - k.vx * 0.025f, k.y - k.vy * 0.025f, k.size * fl + 1.0f, k.c, fl);
            } else {
                k.x += k.vx * dt;
                k.y += k.vy * dt;
                k.vy -= 120.0f * u * dt;
                px_glow(k.x, k.y, k.size, k.c, 0.5f * fl);
            }
            keep.push_back(k);
        }
        fx_sparks_.swap(keep);
        if (fx_sparks_.size() > 600) fx_sparks_.erase(fx_sparks_.begin(), fx_sparks_.end() - 600);
    }
    px_flush();

    if (animating) signal_render(prof::kWakeAnim);
}
