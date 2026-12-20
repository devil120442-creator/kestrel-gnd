// The settings, as a blade of the canopy unfolded up its side of the screen.
//
// The left blade holds the goggle's settings (HUD, DISPLAY, DVR, SYSTEM), the
// right one the air unit's (VIDEO, RADIO) - each the settings for what that
// blade shows. Unfolded, a blade is a column at its edge of the picture, so
// the middle stays clear and a change to the picture or the HUD is seen as it
// is made. Its sections are tabs along the top (Left/Right), its rows a list
// (Up/Down); OK on a row starts changing its value in place - the row opens to
// show the values either side - and OK again applies it.
//
// Drawn the gallery's way, in screen pixels from the top left, y down
// (osd_screen.cpp): one flat ground, a ring on what is selected.

#include "ui/text_wrap.hpp"
#include "hud/osd_detail.hpp"
#include "hud/osd.hpp"
#include "ui/hud_theme.hpp"
#include "hal/wifi_ap.hpp"
#include "third_party/qrcodegen.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kVisibleMax = 16;

// Tab names: AR8030 is the radio, and on the air unit's blade it says so.

// Keep the selection in the middle of the window where the list is long enough
// to allow it, and pinned at the ends where it is not.
int window_start(int sel, int count, int visible) {
    if (count <= visible) return 0;
    int half = (visible - 1) / 2;
    int start = sel - half;
    if (start < 0) start = 0;
    if (start > count - visible) start = count - visible;
    return start;
}

// A QR code's modules, row-major, 1 dark - made again only when its text
// changes (the menu is drawn every frame).
struct Qr {
    std::string text;
    bool made = false;   // tried for this text (n stays 0 if it did not fit)
    int n = 0;
    std::vector<uint8_t> m;
};

const Qr& qr_for(Qr& q, const std::string& text) {
    if (q.made && q.text == text) return q;
    q.text = text; q.made = true; q.n = 0; q.m.clear();
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], code[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    // Medium error correction, raised where the version has room for more:
    // read off a screen, at an angle, through a phone's camera.
    if (text.empty() || !qrcodegen_encodeText(text.c_str(), tmp, code, qrcodegen_Ecc_MEDIUM, 1, 10,
                                              qrcodegen_Mask_AUTO, true))
        return q;
    q.n = qrcodegen_getSize(code);
    q.m.resize((size_t)q.n * q.n);
    for (int y = 0; y < q.n; y++)
        for (int x = 0; x < q.n; x++) q.m[(size_t)y * q.n + x] = qrcodegen_getModule(code, x, y) ? 1 : 0;
    return q;
}

}  // namespace

// side: 0 the goggle's blade, 1 the air unit's. x, y, w, h: the unfolded
// blade, in pixels. u: pixels per 1080p pixel, with the UI scale in it.
void OSD::draw_side_panel(int side, float x, float y, float w, float h, float u, const kestrel_ui::MenuView& v) {
    const HudTheme& T = hud_theme_current();
    const float amber[3] = { 0.95f, 0.79f, 0.30f };
    const float lit_bg[3] = { std::fmin(1.0f, T.ground[0] * 1.6f), std::fmin(1.0f, T.ground[1] * 1.6f),
                              std::fmin(1.0f, T.ground[2] * 1.6f) };
    float tmp[3];
    auto scaled = [&](const float* c, float f) { tmp[0] = c[0] * f; tmp[1] = c[1] * f; tmp[2] = c[2] * f; return (const float*)tmp; };

    const float pad = 22 * u;
    const float f_row = 23 * u, f_val = 20 * u, f_hdr = 15 * u, f_help = 18 * u, f_tab = 21 * u;
    const float row_h = 50 * u;
    const float ring = 3 * u;

    // ---- whose settings, and its sections ----
    px_text(side == 0 ? "GROUND UNIT" : "AIR UNIT", x + pad, y + pad + 14 * u, 15 * u, 0, T.accent, 1.0f);
    const std::vector<int> tabs = ui_side_tabs(side);
    float tx = x + pad;
    const float tab_base = y + pad + 52 * u;
    for (int t : tabs) {
        const bool on = (t == v.tab);
        const float tw = px_text(kTabNames[t], tx, tab_base, f_tab, 0, on ? T.text : T.quiet, on ? 1.0f : 0.8f);
        if (on) px_fill(tx, tab_base + 9 * u, tw, 3 * u, T.accent, 1.0f);
        tx += tw + 26 * u;
    }
    const float list_top = tab_base + 26 * u;
    px_fill(x + pad, list_top - 6 * u, w - 2 * pad, 1.2f * u, T.quiet, 0.3f);

    const std::vector<kestrel_ui::MenuRow>& items = v.rows;
    const int n = (int)items.size();
    int sel = v.selected;
    if (sel < 0) sel = 0;
    if (sel > n - 1) sel = n > 0 ? n - 1 : 0;
    const bool editing = v.editing;

    // ---- what the selected row does, at the foot (worked out first: the list stops above it) ----
    enum { kHelpLines = 10 };
    char line[kHelpLines][96];
    const float* line_col[kHelpLines];
    int nlines = 0;
    const float avail = w - 2 * pad;
    auto wrap = [&](const char* text, const float* col) {
        char cur[96]; cur[0] = '\0';
        const char* p = text;
        while (*p && nlines < kHelpLines) {
            const char* sp = strpbrk(p, " \n");
            size_t wlen = sp ? (size_t)(sp - p) : strlen(p);
            char word[64];
            if (wlen >= sizeof(word)) wlen = sizeof(word) - 1;
            memcpy(word, p, wlen); word[wlen] = '\0';
            char trial[96];
            snprintf(trial, sizeof(trial), "%s%s%s", cur, cur[0] ? " " : "", word);
            if (cur[0] && px_text_w(trial, f_help) > avail) {
                line_col[nlines] = col;
                snprintf(line[nlines++], sizeof(line[0]), "%s", cur);
                snprintf(cur, sizeof(cur), "%s", word);
            } else snprintf(cur, sizeof(cur), "%s", trial);
            if (sp && *sp == '\n' && cur[0] && nlines < kHelpLines) {
                line_col[nlines] = col;
                snprintf(line[nlines++], sizeof(line[0]), "%s", cur);
                cur[0] = '\0';
            }
            p = sp ? sp + 1 : p + strlen(p);
        }
        if (cur[0] && nlines < kHelpLines) { line_col[nlines] = col; snprintf(line[nlines++], sizeof(line[0]), "%s", cur); }
    };
    const float help_col[3] = { T.text[0] * 0.70f, T.text[1] * 0.70f, T.text[2] * 0.70f };
    if (n) {
        // The model's help: what the arrows changed and OK has not sent
        // ("Pending: from -> to"), or what the last change said, then the
        // row's own words; its warning in amber under them.
        const std::string& help = v.help;
        const size_t cut = help.rfind(". OK applies it.\n");
        if (cut != std::string::npos) {
            wrap(help.substr(0, cut + 16).c_str(), T.accent);
            wrap(help.substr(cut + 17).c_str(), help_col);
        } else if (!help.empty()) wrap(help.c_str(), help_col);
        if (!items[sel].warning.empty()) wrap(items[sel].warning.c_str(), amber);
    }
    const float lh = f_help * 1.4f;
    const float help_top = y + h - pad - lh * (float)nlines;
    if (nlines) {
        px_fill(x + pad, help_top - 10 * u, w - 2 * pad, 1.2f * u, T.quiet, 0.35f);
        for (int k = 0; k < nlines; k++)
            px_text(line[k], x + pad, help_top + lh * (float)k + f_help * 0.9f, f_help, 0, line_col[k], 1.0f);
    }

    // ---- SYSTEM > WiFi AP while the access point is up: a phone's camera
    // joins the network from the first code and opens the page from the
    // second. Above the help; the rows stop above them.
    float list_bottom = help_top - 20 * u;
    if (n && items[sel].id == "wifi" && !editing && !v.pending[sel] && wifi_ap_on()) {
        static Qr qr_join, qr_page;
        // The network's name and password from their file, once a second.
        static std::string join_text, page_url;
        static std::chrono::steady_clock::time_point read_at;
        const auto now = std::chrono::steady_clock::now();
        if (join_text.empty() || now - read_at > std::chrono::seconds(1)) {
            read_at = now;
            join_text = wifi_ap_join_text();
            page_url = wifi_ap_page_url();
        }
        const Qr& a = qr_for(qr_join, join_text);
        const Qr& b = qr_for(qr_page, page_url);
        const float gap = 24 * u, f_lab = 17 * u, lab_h = f_lab * 1.8f;
        // As big as the blade's width allows, leaving three rows above them.
        float side_px = (w - 2 * pad - gap) * 0.5f;
        const float room = list_bottom - lab_h - (list_top + 3 * row_h + 20 * u);
        if (side_px > room) side_px = room;
        // At least 2 pixels a module, or no code: a camera cannot read 1.
        const bool fit = a.n && b.n && std::floor(side_px / (float)(a.n + 6)) >= 2 &&
                         std::floor(side_px / (float)(b.n + 6)) >= 2;
        if (fit) {
            const float top = list_bottom - lab_h - side_px;
            const float white[3] = { 1, 1, 1 }, black[3] = { 0, 0, 0 };
            auto draw_qr = [&](const Qr& q, float cx, const char* label) {
                // Dark on light with a quiet zone of 3 modules, whole pixels
                // per module so no edge is smeared.
                const int quiet = 3, total = q.n + 2 * quiet;
                const float m = std::floor(side_px / (float)total);
                const float s = m * (float)total;
                const float qx = std::round(cx - s * 0.5f), qy = std::round(top + (side_px - s));
                px_fill(qx, qy, s, s, white, 1.0f);
                for (int r = 0; r < q.n; r++) {
                    for (int c = 0; c < q.n;) {
                        if (!q.m[(size_t)r * q.n + c]) { c++; continue; }
                        int e = c;
                        while (e < q.n && q.m[(size_t)r * q.n + e]) e++;
                        px_fill(qx + (float)(quiet + c) * m, qy + (float)(quiet + r) * m, (float)(e - c) * m, m, black, 1.0f);
                        c = e;
                    }
                }
                px_text(label, cx, top + side_px + lab_h * 0.75f, f_lab, 1, T.text, 1.0f);
            };
            const float c0 = x + pad + side_px * 0.5f, c1 = x + w - pad - side_px * 0.5f;
            draw_qr(a, c0, "1  JOIN THE WIFI");
            draw_qr(b, c1, "2  WATCH");
            list_bottom = top - 20 * u;
        }
    }

    // ---- the rows ----
    const float open_extra = editing ? row_h * 1.6f : 0.0f;    // the row being changed opens up
    int visible = (int)((list_bottom - list_top - open_extra) / row_h);
    if (visible < 3) visible = 3;
    if (visible > kVisibleMax) visible = kVisibleMax;
    const int start = window_start(sel, n, visible);

    // The value being changed: the model's choice, its neighbours either side.
    const std::vector<std::string>* opts = n ? &items[sel].options : nullptr;
    const int cur = v.option;
    const std::string cur_txt = !n ? std::string()
        : (cur >= 0 && cur < (int)opts->size()) ? (*opts)[cur] : items[sel].value;

    float ry = list_top;
    for (int k = 0; k < visible && start + k < n; k++) {
        const int idx = start + k;
        const kestrel_ui::MenuRow& it = items[idx];
        const char* label = it.name.c_str();
        const bool off = it.disabled;
        if (it.heading) {                              // a group's name, not a row
            px_text(label, x + pad, ry + row_h * 0.72f, f_hdr, 0, T.quiet, 0.9f);
            px_fill(x + pad, ry + row_h * 0.86f, w - 2 * pad, 1.2f * u, T.quiet, 0.3f);
            ry += row_h;
            continue;
        }
        const bool on = (idx == sel);
        if (it.id == "caps") {                         // a list, wrapped where ", " allows
            const float lh = f_row * 1.4f, room = w - 2 * pad;
            const std::vector<std::string> lines = kestrel_ui::wrap_list(it.value, room,
                [&](const std::string& t) { return px_text_w(t.c_str(), f_row); });
            const float rh = std::fmax(row_h, lh * (float)lines.size() + (row_h - lh));
            if (ry + rh > list_bottom + 6 * u) break;  // no room for all of it: stop above the help
            if (on) {
                px_fill(x + pad * 0.5f, ry + 2 * u, w - pad, rh - 4 * u, lit_bg, 0.95f);
                px_frame(x + pad * 0.5f, ry + 2 * u, w - pad, rh - 4 * u, ring, T.accent, 1.0f);
            }
            for (size_t l = 0; l < lines.size(); l++)
                px_text(lines[l].c_str(), x + pad, ry + (row_h - lh) * 0.5f + lh * (float)l + lh * 0.5f + f_row * 0.36f,
                        f_row, 0, scaled(T.text, on ? 1.0f : 0.82f), 1.0f);
            ry += rh;
            continue;
        }
        const bool open_row = on && editing;
        const float rh = open_row ? row_h + open_extra : row_h;
        if (on) {
            px_fill(x + pad * 0.5f, ry + 2 * u, w - pad, rh - 4 * u, lit_bg, 0.95f);
            px_frame(x + pad * 0.5f, ry + 2 * u, w - pad, rh - 4 * u, ring, T.accent, 1.0f);
        }
        const float base = ry + row_h * 0.5f + f_row * 0.36f;
        // A row the air unit does not take: dimmed, selected or not.
        px_text(label, x + pad, base, f_row, 0, off ? T.quiet : scaled(T.text, on ? 1.0f : 0.82f), 1.0f);

        if (open_row) {
            // The values either side of the one in force, as in the old value
            // column: earlier above, later below, fading with distance.
            const int nlad = (int)opts->size(), c = cur;
            const float cy = ry + rh * 0.5f, vx = x + w - pad;
            const float f_cur = 30 * u, f_nb = 18 * u, step = 34 * u;
            for (int d = -1; d <= 1; d++) {
                const int k2 = c + d;
                if (d != 0 && (k2 < 0 || k2 >= nlad)) continue;
                const char* txt = d == 0 ? cur_txt.c_str() : (*opts)[k2].c_str();
                const float fs = d == 0 ? f_cur : f_nb;
                px_text(txt, vx, cy + d * step + fs * 0.36f, fs, 2, d == 0 ? T.accent : T.quiet, d == 0 ? 1.0f : 0.8f);
            }
        } else {
            // The row's value, selected or not, as on every receiver (an
            // action's help says what OK does); a value stepped and not sent
            // wears "*".
            std::string val = it.value;
            if (!val.empty() && v.pending[idx]) val += " *";
            const char* vt = val.c_str();
            if (vt[0]) {
                float vs = f_val;
                const float room = w - 2 * pad - px_text_w(label, f_row) - 16 * u;
                const float vw = px_text_w(vt, vs);
                if (vw > room && room > 0) vs = std::fmax(vs * room / vw, f_val * 0.6f);
                const bool reading = !it.editable && !it.action;
                const float* vc = off ? T.quiet : on ? T.accent : (reading ? T.quiet : T.text);
                px_text(vt, x + w - pad, base, vs, 2, vc, on ? 1.0f : 0.85f);
            }
        }
        ry += rh;
    }
    // Say when there is more above or below.
    auto arrow = [&](float cx, float cy, bool up) {
        const float s = 6 * u;
        const float p[8] = { cx - s, up ? cy + s * 0.5f : cy - s * 0.5f,  cx + s, up ? cy + s * 0.5f : cy - s * 0.5f,
                             cx, up ? cy - s * 0.5f : cy + s * 0.5f,  cx, up ? cy - s * 0.5f : cy + s * 0.5f };
        px_quad(p, T.quiet, 0.8f);
    };
    if (start > 0) arrow(x + w * 0.5f, list_top + 2 * u, true);
    if (start + visible < n) arrow(x + w * 0.5f, list_bottom + 6 * u, false);
}

// The canopy awake, drawn over the HUD: the two blades' names while one is
// being picked, a blade unfolded into its settings, the
// right blade unfolded into the channel band. fh is the frustum's half height.
void OSD::draw_canopy_ui(int W, int H, const CanopyIn& geo) {
    const float fh = geo.frustum_h;
    // VIDEO needs a link: unlinked, the air unit's side holds RADIO (Bind) only.
    // Under the lock the keys take, the clamp too: menu_tab and menu_index are theirs as well.
    // The model (ui/) moves with the link (VIDEO goes with it) and the rows
    // that come and go; read in again a few times a second, and copied for
    // this frame under the lock the keys take.
    kestrel_ui::MenuView view;
    pthread_mutex_lock(&osd_mutex);
    {
        const uint64_t now = kestrel_ui::monotonic_us();
        ui_from_osd();
        if (now - ui_refreshed_us_ > 250000) { ui_update(now); ui_refreshed_us_ = now; }
        ui_ctl_.tick(now);
        ui_to_osd();
        view = ui_.view(now);
    }
    pthread_mutex_unlock(&osd_mutex);

    const HudTheme& T = hud_theme_current();
    int px, py, pw, ph;
    dev->picture_rect(W, H, px, py, pw, ph);
    const float u0 = ph / 1080.0f;
    const float u = u0 * osd_vars.ui_scale;
    auto ease = [](float t) { return t * t * (3.0f - 2.0f * t); };
    auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
    const float open_any = std::max(ui_open_[0], ui_open_[1]);

    px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, 1.0f);
    // Picking: each blade's name over it, slanted and in depth with it
    // (draw_canopy_pick), under anything unfolding.
    const float pick = ui_wake_ * (1.0f - open_any) * (1.0f - ui_band_);
    if (pick > 0.003f) {
        px_flush();
        draw_canopy_pick(geo, pick);
        px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, 1.0f);
    }

    // A blade unfolded up its side into its settings.
    for (int side = 0; side < 2; side++) {
        const float t = ui_open_[side];
        if (t <= 0.003f) continue;
        float bx, by, bw, bh;
        ui_blade_rect(side, W, H, fh, bx, by, bw, bh);
        const float ow = 0.34f * pw, oy = py + 0.06f * ph, oh = 0.92f * ph;
        const float ox = side == 0 ? (float)px : px + pw - ow;
        const float e = ease(t);
        const float x = mix(bx, ox, e), y = mix(by, oy, e), w = mix(bw, ow, e), h = mix(bh, oh, e);
        px_fill(x, y, w, h, T.ground, 0.94f * std::min(1.0f, t * 1.6f));
        px_fill(x, y, w, 3 * u0, T.accent, t);
        if (t > 0.5f) {
            px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, (t - 0.5f) * 2.0f);
            draw_side_panel(side, x, y, w, h, u, view);
            px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, 1.0f);
        }
    }

    // The right blade unfolded along the bottom, into the channel band. The
    // analog page unfolds the same way into a panel of its own instead: 95 %
    // of the picture's width and height, centred (its eleven bands need the
    // height to be read on a goggle), as dark as the side panels: its small
    // words are read against it, not against the picture.
    if (ui_band_ > 0.003f) {
        const float t = ui_band_, e = ease(t);
        const bool panel = analog_on();
        const float ow = 0.34f * pw, fx = px + pw - ow, fy = py + 0.06f * ph, fh2 = 0.92f * ph;   // from the unfolded blade
        const float bx = panel ? px + 0.025f * pw : (float)px, bw = panel ? 0.95f * pw : (float)pw;
        // (The HD band is taller as UI Scale grows, so its chart keeps its height under bigger words.)
        const float share = std::clamp(0.41f * osd_vars.ui_scale, 0.22f, 0.9f);
        const float by = panel ? py + 0.025f * ph : py + (1.0f - share) * ph, bh = panel ? 0.95f * ph : share * ph;
        const float x = mix(fx, bx, e), y = mix(fy, by, e), w = mix(ow, bw, e), h = mix(fh2, bh, e);
        if (panel) {
            px_fill(x, y, w, h, T.ground, 0.94f * std::min(1.0f, t * 1.6f));
            px_fill(x, y, w, 3 * u0, T.accent, t);      // the accent line the side panels have
        } else {
            // Soft at the top, so the picture runs into it.
            px_fill(x, y, w, h * 0.14f, T.ground, 0.45f * t);
            px_fill(x, y + h * 0.14f, w, h * 0.86f, T.ground, 0.9f * t);
        }
        const float bt = (t - 0.5f) * 2.0f;
        if (t > 0.5f && (analog_on() ? draw_analog_band(W, H, x, y, w, h, bt) : draw_channel_band(W, H, x, y, w, h, bt))) {
            phase_lock_.store(true, std::memory_order_relaxed);
            signal_render(prof::kWakeAnim);
        }
        px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, 1.0f);
    }
    // HUD > Trick Library: a page over the whole picture, animated for as long as it shows.
    if (ui_lib_ > 0.003f) {
        draw_trick_library(W, H, (float)px, (float)py, (float)pw, (float)ph, ui_lib_);
        phase_lock_.store(true, std::memory_order_relaxed);
        signal_render(prof::kWakeAnim);
        px_begin(W, H, px + pw * 0.5f, py + ph * 0.5f, 1.0f, 1.0f);
    }
    px_flush();
}

void OSD::draw_menu(Frame& f) {
    auto& screen_w = f.screen_w;
    auto& screen_h = f.screen_h;
    auto& tmp = f.tmp;
    auto& model_l = f.model_l;
    auto& model_r = f.model_r;
    auto& frustum_h = f.frustum_h;
    auto& frustum_w = f.frustum_w;
    auto& is_menu_open = f.is_menu_open;
    auto& s = f.s;
    // The canopy awake: labels over the blades, a blade unfolded into its
    // settings, the channel band. Last, over the HUD.
    if (is_menu_open) {
        CanopyIn geo;
        geo.frustum_w = frustum_w;
        geo.frustum_h = frustum_h;
        geo.overscan  = 0.02f;
        geo.s         = s;
        geo.place     = f.edges;   // the blades' names where the blades are
        geo.model_l   = model_l;
        geo.model_r   = model_r;
        geo.vp        = f.vp_l;
        geo.vp_r      = f.vp_r;
        draw_canopy_ui(screen_w, screen_h, geo);
        canvas_->set_fade(1.0f);
    }
}
