// HUD > Stats on the AR9311 receivers: the VRX Pro's stats screen (hud/osd_gallery.cpp,
// stats_layer_static / stats_layer_dynamic / draw_stats_screen) drawn with LVGL from the
// StatsView the app works out (app/ascent_stats.cpp, the same build_stats). The same layout, in
// the same 680 x 383 box scaled to the screen: the figures; latency picture by picture, its
// stages stacked, with the frame spacing over it; the link's lane and its settings' rows under
// it; on the right the live picture, the screen, the latency's distribution and the slowest
// slice's timeline with its table. The screen's clock lock (these receivers' Refresh Sync) is
// said on the screen's line.
//
// What it costs: these receivers repaint a whole 1080p frame in ~30 ms, so the page is repainted
// only when a new view comes (a few times a second; less for the long windows), its figures
// changing twice a second. The chart does not scroll in between. The live picture shows through
// a hole: the video plane is full screen here (no scaling), so it is that part of the picture.
#include "view.hpp"
#include "ui/gallery_stats.hpp"
#include "ui/hud_theme.hpp"
#include "system/air/power.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace kestrel_ui {
namespace {

const float kStageCol[StatsFrame::kStages][3] = {
    { 1.00f, 0.42f, 0.42f }, { 0.10f, 0.83f, 0.64f }, { 0.95f, 0.79f, 0.30f }, { 1.00f, 0.54f, 0.30f } };
const char* const kWinTime[5] = { "-2 s", "-5 s", "-10 s", "-1 min", "-3 min" };
const float kLime[3] = { 0.70f, 1.00f, 0.00f };
const float kViolet[3] = { 0.78f, 0.58f, 1.00f };
const float kAmber[3] = { 0.95f, 0.79f, 0.30f };
const float kRed[3] = { 1.00f, 0.30f, 0.30f };
const float kMagenta[3] = { 1.00f, 0.42f, 0.86f };
const float kWhite[3] = { 1.0f, 1.0f, 1.0f };
const float kExpCol[3] = { 0.60f, 0.68f, 0.82f };
const float kDark[3] = { 0.06f, 0.07f, 0.10f };

// The VRX Pro's box: positions in it (osd_gallery.cpp).
constexpr float kx0 = 42, kx1 = 418, kchY = 84, kchH = 128, kbase = kchY + kchH;   // latency chart
constexpr float klb = 300, klh = 46;                                              // link lane
constexpr float krow = klb + 6, krh = 11, krp = 13;                               // link settings rows
constexpr float khx = 464, khy = 166, khw = 208, khh = 46;                        // histogram (under the screen's two lines)

lv_color_t colour(const float* rgb) { return lv_color_make(uint8_t(rgb[0] * 255), uint8_t(rgb[1] * 255), uint8_t(rgb[2] * 255)); }
lv_opa_t opa(float v) { return lv_opa_t(std::clamp(v * 255.0f, 0.0f, 255.0f)); }

// A rectangle in screen pixels.
void fill(lv_layer_t* layer, float x, float y, float w, float h, const float* c, float a) {
    if (w <= 0 || h <= 0 || a <= 0.003f) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = colour(c);
    d.bg_opa = opa(a);
    d.border_opa = LV_OPA_TRANSP;
    const lv_area_t r{ int32_t(std::lround(x)), int32_t(std::lround(y)), int32_t(std::lround(x + w)) - 1,
                       int32_t(std::lround(y + h)) - 1 };
    if (r.x2 >= r.x1 && r.y2 >= r.y1) lv_draw_rect(layer, &d, &r);
}
void ring(lv_layer_t* layer, float x, float y, float w, float h, float t, const float* c, float a) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = colour(c);
    d.border_opa = opa(a);
    d.border_width = std::max(1, int(std::lround(t)));
    const lv_area_t r{ int32_t(std::lround(x - t)), int32_t(std::lround(y - t)), int32_t(std::lround(x + w + t)) - 1,
                       int32_t(std::lround(y + h + t)) - 1 };
    lv_draw_rect(layer, &d, &r);
}
std::string fmt(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

}  // namespace

void View::update_stats(uint64_t now) {
    const bool open = model_.stats_open;
    if (lv_obj_has_flag(stats_obj_, LV_OBJ_FLAG_HIDDEN) == open) {
        if (open) lv_obj_remove_flag(stats_obj_, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(stats_obj_, LV_OBJ_FLAG_HIDDEN);
    }
    if (!open) {
        stats_shown_ = false;
        stats_view_.reset();
        stats_figures_.reset();
        return;
    }
    const auto& v = model_.backend.stats;
    const bool fresh = v && model_.backend.stats_revision != stats_revision_;
    if (!stats_shown_ || fresh || stats_theme_ != model_.theme) {
        if (v) {
            // The figures twice a second, and at once on another window (the VRX Pro's stats_shown_).
            if (!stats_figures_ || now - stats_full_us_ >= 500000 || stats_figures_->window_s != v->window_s) {
                stats_figures_ = v;
                stats_full_us_ = now;
            }
            stats_view_ = v;
        }
        lv_obj_invalidate(stats_obj_);
    }
    stats_shown_ = true;
    stats_revision_ = model_.backend.stats_revision;
    stats_theme_ = model_.theme;
}

void View::draw_stats(lv_layer_t* layer) {
    draw_stats_page(layer, stats_view_.get(), stats_figures_.get(), 0, 0, float(width_), float(height_), nullptr);
}

// The page in the box bx, by, bw x bh (the screen, or the strip's STATS tile).
// live: what goes in the live picture's slot - null on the screen, where the
// slot is a hole onto the video plane; in the tile, the sampled live picture.
void View::draw_stats_page(lv_layer_t* layer, const StatsView* view, const StatsView* figures, float bx, float by, float bw,
                           float bh, const Picture* live) {
    const auto& theme = hud_theme_at(model_.theme);
    const float* ink = theme.text;
    const float* quiet = theme.quiet;
    const float* data = theme.data;
    const float panel[3] = { theme.ground[0] * 0.45f, theme.ground[1] * 0.45f, theme.ground[2] * 0.45f };
    // The VRX Pro's 680 x 383 box over ours: as wide, centred.
    const float m = bw / 680.0f, ox = bx, oy = by + (bh - 383.0f * m) * 0.5f, fs = m * 0.8f;
    auto X = [&](float a) { return ox + a * m; };
    auto Yd = [&](float a) { return oy + a * m; };
    // align: 0 from x, 1 centred on it, 2 ending at it (the VRX Pro's)
    auto text = [&](const std::string& s, float x, float y, float px, int align, const float* c, float a = 1) {
        if (s.empty()) return;
        if (align == 1) x -= text_.canvas_advance(s, px) * 0.5f;
        text_.canvas(layer, s, x, y, px, align == 2, c, a);
    };
    auto tw = [&](const std::string& s, float px) { return text_.canvas_advance(s, px); };
    auto box = [&](float x, float y, float w, float h, const float* c, float a) { fill(layer, X(x), Yd(y), w * m, h * m, c, a); };
    auto dashed_h = [&](float xa, float xb, float y, float t, float dash, float gap, const float* c, float a) {
        for (float x = xa; x < xb; x += dash + gap) box(x, y - t * 0.5f, std::min(dash, xb - x), t, c, a);
    };
    auto dashed_v = [&](float x, float ya, float yb, float t, float dash, float gap, const float* c, float a) {
        for (float y = ya; y < yb; y += dash + gap) box(x - t * 0.5f, y, t, std::min(dash, yb - y), c, a);
    };

    // The page, with the live picture's slot cut out of it.
    const float pipx = 464, pipy = 10, pipw = 208, piph = 117;
    fill(layer, bx, by, X(pipx) - bx, bh, panel, 1);
    fill(layer, X(pipx), by, pipw * m, Yd(pipy) - by, panel, 1);
    fill(layer, X(pipx), Yd(pipy + piph), pipw * m, by + bh - Yd(pipy + piph), panel, 1);
    fill(layer, X(pipx + pipw), by, bx + bw - X(pipx + pipw), bh, panel, 1);
    if (live && live->image && live->image->width > 0 && live->image->height > 0) {
        // The sampled live picture, as large as fits the slot, centred.
        const float iw = float(live->image->width), ih = float(live->image->height);
        const float s = std::min(pipw * m / iw, piph * m / ih);
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = &live->dsc;
        d.scale_x = d.scale_y = std::max(1, int(std::lround(s * LV_SCALE_NONE)));
        d.pivot = { 0, 0 };
        d.antialias = 1;
        const int x = int(std::lround(X(pipx + pipw * 0.5f) - iw * s * 0.5f)), y = int(std::lround(Yd(pipy + piph * 0.5f) - ih * s * 0.5f));
        const lv_area_t area{ x, y, x + live->image->width - 1, y + live->image->height - 1 };
        lv_draw_image(layer, &d, &area);
    } else if (live) {
        fill(layer, X(pipx), Yd(pipy), pipw * m, piph * m, kDark, 1);
    }
    ring(layer, X(pipx), Yd(pipy), pipw * m, piph * m, 3 * m, theme.accent, 1);
    {
        // LIVE while pictures come (any shown in the last two seconds), else LAST FRAME (the VRX Pro's).
        const bool fresh = view && view->fps_now > 0;
        const std::string live = fresh ? "LIVE" : "LAST FRAME";
        const float fp = 8 * m, w = tw(live, fp) + fp;
        fill(layer, X(pipx + 4), Yd(pipy + 4), w, fp * 1.5f, fresh ? theme.accent : quiet, 0.95f);
        text(live, X(pipx + 4) + fp * 0.5f, Yd(pipy + 4) + fp * 1.12f, fp, 0, theme.ground);
        if (model_.backend.video.height > 0) {
            const int vh = model_.backend.video.height == 1088 ? 1080 : model_.backend.video.height;
            const std::string mode = fmt("%.0fp", vh);
            const float mw = tw(mode, fp) + fp;
            fill(layer, X(pipx + pipw - 4) - mw, Yd(pipy + 4), mw, fp * 1.5f, quiet, 0.95f);
            text(mode, X(pipx + pipw - 4) - mw + fp * 0.5f, Yd(pipy + 4) + fp * 1.12f, fp, 0, theme.ground);
        }
    }
    const StatsView* v = view;
    const StatsView* sh = figures ? figures : v;
    if (!v || !sh) {
        text("STATS", X(kx0), Yd(40), 16 * fs, 0, ink);
        text("Waiting for the first pictures", X(kx0), Yd(62), 10 * fs, 0, quiet);
        return;
    }
    const int wi = sh->window_s >= 180 ? 4 : sh->window_s >= 60 ? 3 : sh->window_s >= 10 ? 2 : sh->window_s >= 5 ? 1 : 0;

    // ---- the header ----
    auto chip = [&](float x, const char* label, const std::string& val) {
        text(label, X(x), Yd(16), 11 * fs, 0, quiet);
        text(val, X(x), Yd(40), 16 * fs, 0, ink);
    };
    {
        std::string b = fmt("%.0f", sh->fps_now) + "/" + fmt("%.0f", sh->fps_dec_now);
        chip(kx0, "SHOWN/DECODED", b);
        text("fps", X(kx0) + tw(b, 16 * fs) + 3 * m, Yd(40), 10 * fs, 0, quiet);
        b = fmt("%.1f", sh->video_now);
        chip(130, "BITRATE", b);
        text("Mbps", X(130) + tw(b, 16 * fs) + 3 * m, Yd(40), 10 * fs, 0, quiet);
        text("SMOOTH", X(190), Yd(16), 11 * fs, 0, quiet);
        box(190, 28, 9, 9, !sh->pacing ? quiet : sh->on_target_pct >= 99.0f ? kLime : sh->on_target_pct >= 95.0f ? kAmber : kRed, 1);
        text(sh->pacing ? fmt("%.1f%%", sh->on_target_pct) : "--", X(204), Yd(40), 16 * fs, 0, ink);
        chip(262, "MCS / SNR", sh->freq_mhz > 0 ? fmt("%.0f", ar_mcs_label(sh->mcs_now)) + " / " + fmt("%.0f", (int)sh->snr_now) : "--");
        b = sh->freq_mhz > 0 ? fmt("%.0f", sh->freq_mhz) : "--";
        chip(338, "CHANNEL", b);
        float cx = X(338) + tw(b, 16 * fs);
        static const char* const kBw[6] = { "1.25", "2.5", "5", "10", "20", "40" };
        if (sh->freq_mhz > 0 && sh->bw_idx >= 0 && sh->bw_idx < 6) {
            const std::string w = std::string(kBw[sh->bw_idx]) + " MHz";
            text(w, cx + 4 * m, Yd(40), 11 * fs, 0, quiet);
            cx += 4 * m + tw(w, 11 * fs);
        }
        if (sh->freq_mhz > 0 && sh->frame_us > 0) {
            text("RF FRAME", cx + 8 * m, Yd(16), 11 * fs, 0, quiet);
            text(fmt("%.2f ms", sh->frame_us / 1000.0f), cx + 8 * m, Yd(40), 11 * fs, 0, ink);
        }
    }
    {
        const float rf2 = 10 * fs;
        auto fig = [&](float x, const char* label, const std::string& val, const float* col = nullptr) {
            text(label, X(x), Yd(62), rf2, 0, quiet);
            text(val, X(x + tw(label, rf2) / m + 3), Yd(62), rf2, 0, col ? col : ink);
        };
        auto temp = [&](float right, const char* label, float c) {
            const std::string val = c < 0 ? "--" : fmt("%.0f C", c);
            const float x = right - (tw(label, rf2) + tw(val, rf2)) / m - 3;
            fig(x, label, val, c < 0 ? nullptr : c >= 90 ? kRed : c >= 80 ? kAmber : ink);
            return x;
        };
        std::string b = fmt("%.0f%%", sh->link_use);
        fig(kx0, "LINK USE", b);
        b = fmt("%.0f", sh->lost_total);
        fig(104, "LOST", b);
        const float rx = 104 + (tw("LOST", rf2) + tw(b, rf2)) / m + 3 + 16;
        b = !sh->resend_known ? "--" : sh->stall_frames ? fmt("%.0f", sh->resent_blocks) + ", " + fmt("%.0f", sh->stall_frames) + " stalled"
                                                        : fmt("%.0f", sh->resent_blocks);
        fig(rx, "RESENT", b, sh->resend_known && sh->stall_frames ? kRed : nullptr);
        const float vrx = temp(kx1, "VRX TEMP", sh->vrx_temp_c);
        temp(vrx - 16, "VTX TEMP", sh->vtx_temp_c);
    }

    // ---- the latency chart ----
    const float mx = std::max(40.0f, std::min(100.0f, std::ceil(sh->p99 * 1.3f / 10.0f) * 10.0f));
    auto Yl = [&](float ms) { return kbase - std::min(ms, mx) / mx * kchH; };   // box units
    for (int ms = 5; ms <= int(mx + 0.01f); ms += 5)
        dashed_h(kx0, kx1, Yl(float(ms)), ms % 10 ? 0.8f : 1.0f, 3, 5, data, ms % 10 ? 0.12f : 0.25f);
    for (int ms = 0; ms <= int(mx + 0.01f); ms += 5) text(fmt("%.0f", ms), X(kx0 - 5), Yd(Yl(float(ms))) + 3.2f * m, 8.5f * fs, 2, quiet);
    text("ms", X(kx0 - 5), Yd(kchY - 6), 11 * fs, 2, quiet);
    text("I", X(kx0 - 5), Yd(kbase + 13), 11 * fs, 2, quiet);
    // the frame spacing, over the chart
    {
        float x = X(kx0);
        auto put = [&](const std::string& t, const float* col) { text(t, x, Yd(kchY - 6), 9 * fs, 0, col); x += tw(t, 9 * fs) + 7 * m; };
        put("frame spacing", quiet);
        if (sh->pacing && sh->sp_n && sh->sp_src_ms > 0) {
            const float n = float(sh->sp_n);
            auto pct = [&](uint32_t c) { return 100.0f * float(c) / n; };
            put(fmt("on target %.1f%%", sh->on_target_pct), ink);
            put(fmt("early %.1f%%", pct(sh->sp[0] + sh->sp[1])) + fmt("   late %.1f%%", pct(sh->sp[3] + sh->sp[4])) +
                    fmt("   a frame late %.1f%%", pct(sh->sp[5])) + fmt("   later %.1f%%", pct(sh->sp[6] + sh->sp[7])) +
                    fmt("   at %.0f fps", 1000.0f / sh->sp_src_ms) + (sh->sp_src_nominal ? " (nominal)" : ""),
                quiet);
        } else {
            put("n/a (needs vsync)", quiet);
        }
    }
    // the key, along the chart's top right
    {
        const float kw = tw("keyframe", 11 * fs) / m;
        text("keyframe", X(kx1), Yd(kchY + 14), 11 * fs, 2, quiet);
        box(kx1 - kw - 8.5f, kchY + 14 - 7, 1.0f, 7, kAmber, 0.7f);
        box(kx1 - kw - 11, kchY + 14 - 10.5f, 6, 4, kAmber, 1);
        const float sx = kx1 - kw - 20, sw = tw("skipped", 11 * fs) / m;
        text("skipped", X(sx), Yd(kchY + 14), 11 * fs, 2, quiet);
        box(sx - sw - 6, kchY + 14 - 8, 1.6f, 8, kRed, 1);
        if (sh->resend_known) {
            const float rx = sx - sw - 20;
            text("resent", X(rx), Yd(kchY + 14), 11 * fs, 2, quiet);
            box(rx - tw("resent", 11 * fs) / m - 6, kchY + 14 - 8, 1.6f, 8, kMagenta, 1);
        }
    }
    const int C = StatsView::kCols, Cd = C - 1;   // the newest column is still filling: not drawn
    const float colw = (kx1 - kx0) / float(Cd);
    auto cx0 = [&](int i) { return kx0 + float(i) * colw; };
    // A column without a picture holds the last one before it, up to 250 ms (the VRX Pro's).
    int held[StatsView::kCols];
    {
        const int hold = v->col_us ? int(250000 / v->col_us) : 0;
        int last = -1;
        for (int i = 0; i < C; i++) {
            if (v->have[i]) last = i;
            held[i] = last >= 0 && i - last <= hold ? last : -1;
        }
    }
    // the stages stacked, each its waiting share first (paler), the total over them
    for (int i = 0; i < Cd; i++) {
        if (!v->have[i]) continue;
        float acc = 0;
        for (int k = 0; k < StatsFrame::kStages; k++) {
            const float st = v->stage[k][i], wt = std::min(st, v->wait[k][i]);
            const float pale[3] = { 0.5f + 0.5f * kStageCol[k][0], 0.5f + 0.5f * kStageCol[k][1], 0.5f + 0.5f * kStageCol[k][2] };
            if (wt > 0) { box(cx0(i), Yl(acc + wt), colw + 0.4f, Yl(acc) - Yl(acc + wt), pale, 0.8f); }
            box(cx0(i), Yl(acc + st), colw + 0.4f, Yl(acc + wt) - Yl(acc + st), kStageCol[k], 0.8f);
            acc += st;
        }
        box(cx0(i), Yl(v->total[i]) - 0.6f, colw + 0.4f, 1.2f, kWhite, 0.9f);
        // a keyframe: a stem from the column's mean up to its own latency, a dot on top
        if (v->kmax[i] > 0) {
            const float xc = cx0(i) + colw * 0.5f;
            if (v->kmax[i] > v->total[i]) box(xc - 0.5f, Yl(v->kmax[i]), 1.0f, Yl(v->total[i]) - Yl(v->kmax[i]), kAmber, 0.7f);
            box(xc - 2.2f, Yl(v->kmax[i]) - 1.3f, 4.4f, 2.6f, kAmber, 1);
            box(xc - 1.3f, Yl(v->kmax[i]) - 2.2f, 2.6f, 4.4f, kAmber, 1);
        }
    }
    dashed_h(kx0, kx1, Yl(sh->p50), 1.2f, 7, 4, data, 1);
    dashed_h(kx0, kx1, Yl(sh->p99), 1.2f, 7, 4, kAmber, 1);
    text("p50", X(kx1 + 4), Yd(Yl(sh->p50)) + 4 * m, 11 * fs, 0, data);
    text("p99", X(kx1 + 4), Yd(Yl(sh->p99)) + 4 * m, 11 * fs, 0, kAmber);
    // the worst moment, if it stands out from the rest
    if (v->worst_col >= 0 && v->tmax[v->worst_col] > std::max(2.2f * v->p50, v->p50 + 15.0f)) {
        const float wx = cx0(v->worst_col) + colw * 0.5f;
        dashed_v(wx, kchY - 4, kbase, 1.2f, 4, 3, kRed, 1);
        const bool left = wx > kx1 - 70;
        text("worst", X(left ? wx - 4 : wx + 4), Yd(kchY + 11), 11 * fs, left ? 2 : 0, kRed);
    }
    {
        int keys = 0, have = 0;
        for (int i = 0; i < C; i++) { keys += v->key[i] ? 1 : 0; have += v->have[i] ? 1 : 0; }
        if (keys * 10 < have * 7)
            for (int i = 0; i < Cd; i++) if (v->key[i]) box(cx0(i) + colw * 0.5f - 1, kbase + 6, 2, 7, quiet, 1);
    }
    for (int i = 0; i < Cd; i++) {
        const float xc = cx0(i) + colw * 0.5f;
        if (v->skip[i]) box(xc - 0.8f, kchY, 1.6f, 6, kRed, 1);
        if (v->resent[i]) { const float h = v->resent[i] > 1 ? 10.0f : 6.0f; box(xc - 0.8f, kbase - h, 1.6f, h, kMagenta, 1); }
        if (v->stall[i]) box(xc - 0.8f, kbase - 14, 1.6f, 14, kRed, 1);
    }

    // ---- the link lane ----
    float lmx = 40.0f;
    for (int i = 0; i < Cd; i++) if (v->have[i]) lmx = std::max({ lmx, v->video[i], v->link[i], v->bw_mhz[i] });
    lmx = std::ceil(lmx / 20.0f) * 20.0f;
    auto Yk = [&](float mbps) { return klb - std::min(mbps, lmx) / lmx * klh; };
    {
        const int step = lmx <= 40.5f ? 10 : lmx <= 80.5f ? 20 : 40;
        for (int mb = step; mb <= int(lmx + 0.5f); mb += step)
            dashed_h(kx0, kx1, Yk(float(mb)), mb % 20 ? 0.8f : 1.0f, 3, 5, quiet, mb % 20 ? 0.2f : 0.4f);
        text("Mbps", X(kx0 - 5), Yd(klb - klh - 7), 11 * fs, 2, quiet);
        for (int mb = 0; mb <= int(lmx + 0.5f); mb += 2 * step)
            text(fmt("%.0f", mb), X(kx0 - 5), Yd(Yk(float(mb))) + 3.2f * m, 9 * fs, 2, quiet);
    }
    {
        float kx = kx0;
        auto key = [&](const char* label, const float* col, int shape) {
            if (shape == 0) box(kx, klb - klh - 15, 10, 8, col, 0.55f);
            else if (shape == 1) box(kx, klb - klh - 11.5f, 10, 1.6f, col, 1);
            else box(kx + 4, klb - klh - 16, 2.4f, 9, col, 1);
            text(label, X(kx + 14), Yd(klb - klh - 7), 11 * fs, 0, ink);
            kx += 14 + tw(label, 11 * fs) / m + 4 + 14;
        };
        key("video rate", data, 0);
        key("link capacity", kWhite, 1);
        key("lost pictures", kRed, 2);
        key("distance", kViolet, 1);
    }
    float dmx = 10.0f;
    for (float s : { 10.0f, 20.0f, 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f, 20000.0f })
        if (s >= v->dist_max) { dmx = s; break; }
    for (int i = 0; i < Cd; i++) {
        if (held[i] < 0) continue;
        const int h = held[i];
        box(cx0(i), Yk(v->video[h]), colw + 0.4f, klb - Yk(v->video[h]), data, 0.5f);
        box(cx0(i), Yk(v->link[h]) - 0.5f, colw + 0.4f, 1.0f, kWhite, 0.7f);
        if (v->dist_have[h]) box(cx0(i), klb - std::min(v->dist[h], dmx) / dmx * klh - 0.6f, colw + 0.4f, 1.2f, kViolet, 0.95f);
    }
    for (int i = 0; i < Cd; i++) if (v->lost[i]) box(cx0(i) + colw * 0.5f - 1.5f, klb - 8, 3, 8, kRed, 1);
    {
        struct Fig { float y; std::string t; const float* col; };
        std::vector<Fig> fg;
        fg.push_back({ Yk(std::max(sh->link_now, 0.0f)) + 4, fmt("%.1f Mb", std::max(sh->link_now, 0.0f)), kWhite });
        fg.push_back({ Yk(std::max(sh->video_now, 0.0f)) + 4, fmt("%.1f Mb", std::max(sh->video_now, 0.0f)), data });
        if (sh->dist_now >= 0) fg.push_back({ klb - std::min(float(sh->dist_now), dmx) / dmx * klh + 4, fmt("%.0f m", sh->dist_now), kViolet });
        std::sort(fg.begin(), fg.end(), [](const Fig& a, const Fig& b) { return a.y < b.y; });
        for (size_t i = 1; i < fg.size(); i++) fg[i].y = std::max(fg[i].y, fg[i - 1].y + 12);
        float foot = klb + 4;
        for (int i = int(fg.size()) - 1; i >= 0; i--) { fg[i].y = std::min(fg[i].y, foot); foot = fg[i].y - 12; }
        for (const auto& f : fg) text(f.t, X(kx1 + 4), Yd(f.y), 11 * fs, 0, f.col);
        text(fmt("%.0f m", dmx), X(kx1 - 2), Yd(klb - klh) + 9 * m, 9 * fs, 2, kViolet, 0.85f);
        text(fmt("%.0f", dmx / 2), X(kx1 - 2), Yd(klb - klh * 0.5f) + 3.2f * m, 9 * fs, 2, kViolet, 0.85f);
    }
    // the link's settings, a row each: a segment per run of one value, the value written in it
    {
        auto shade = [](const float* base, float t, float* out) {
            t = std::max(-1.0f, std::min(1.0f, t));
            const float g = (base[0] + base[1] + base[2]) / 3;
            for (int c = 0; c < 3; c++) {
                const float x = std::max(0.0f, std::min(1.0f, g + (base[c] - g) * 1.25f));
                out[c] = t >= 0 ? x + (1 - x) * 0.32f * t : x * (1 + 0.42f * t);
            }
        };
        auto ramp = [](float x, float lo, float hi) { return 2 * std::max(0.0f, std::min(1.0f, (x - lo) / (hi - lo))) - 1; };
        auto row = [&](int r, bool bridge, auto value, auto paint, auto name) {
            const float y = krow + r * krp;
            float row_end = 0;
            int i = 0;
            while (i < Cd) {
                const int val = value(i);
                if (!val) { i++; continue; }
                int j = i;
                while (j + 1 < Cd && (value(j + 1) == val || (bridge && !value(j + 1)))) j++;
                const float xa = cx0(i), xb = j == Cd - 1 ? kx1 : cx0(j + 1);
                float col[3], sheen[3];
                paint(val, col);
                for (int c = 0; c < 3; c++) sheen[c] = 0.45f + 0.55f * col[c];
                box(xa, y, xb - xa - 0.8f, krh, col, 1);
                box(xa, y, xb - xa - 0.8f, 1.4f, sheen, 0.75f);
                const bool light = 0.299f * col[0] + 0.587f * col[1] + 0.114f * col[2] > 0.55f;
                const std::string t = name(val);
                std::string num;
                for (char ch : t) { if (ch >= '0' && ch <= '9') num += ch; else if (!num.empty()) break; }
                const float wf = tw(t, 9 * fs) / m, ws = tw(num, 9 * fs) / m;
                const float x0 = std::max(xa + 4, row_end + 3);
                if (xb - x0 >= wf + 4) { text(t, X(x0), Yd(y + 8.5f), 9 * fs, 0, light ? kDark : kWhite); row_end = x0 + wf; }
                else if (xb - x0 >= ws + 3) { text(num, X(x0), Yd(y + 8.5f), 9 * fs, 0, light ? kDark : kWhite); row_end = x0 + ws; }
                else if (j == Cd - 1) text(t, X(kx1 + 4), Yd(y + 8.5f), 9 * fs, 0, ink);
                else if (xa >= row_end + 2 && xa + ws + 6 <= kx1) {
                    // the number on a dark tag over the segments after it, its edge where the run starts
                    box(xa, y, ws + 6, krh, kDark, 0.85f);
                    box(xa, y, 0.8f, krh, kWhite, 1);
                    text(num, X(xa + 3), Yd(y + 8.5f), 9 * fs, 0, kWhite);
                    row_end = xa + ws + 6;
                }
                i = j + 1;
            }
        };
        row(0, true, [&](int i) { return held[i] >= 0 ? v->mcs[held[i]] + 1 : 0; },
            [&](int val, float* c) { shade(kStageCol[1], -ramp(float(val - 1), 0, 13), c); },
            [&](int val) { return fmt("MCS %.0f", ar_mcs_label(val - 1)); });
        row(1, false, [&](int i) { return held[i] >= 0 ? int(v->freq[held[i]]) : 0; },
            [&](int val, float* c) { shade(kStageCol[0], -ramp(float(val), 5650, 5900), c); },
            [&](int val) { return fmt("%.0f", val); });
        row(2, false, [&](int i) { return held[i] >= 0 ? int(v->bw_mhz[held[i]] + 0.5f) : 0; },
            [&](int val, float* c) { shade(kStageCol[2], -ramp(std::log2(float(val)), std::log2(5.0f), std::log2(40.0f)), c); },
            [&](int val) { return fmt("%.0f MHz", val); });
        row(3, false, [&](int i) { return held[i] >= 0 ? int(v->air_dbm[held[i]] + 0.5f) : 0; },
            [&](int val, float* c) { shade(kStageCol[3], -ramp(float(val), 13, 26), c); },
            [&](int val) { const int mw = ar_air_mw_from_dbm(val); return mw >= 1000 ? ar_pwr_text(mw) : fmt("%.0f mW", mw); });
    }
    text(kWinTime[wi], X(kx0), Yd(370), 11 * fs, 0, quiet);
    text("now", X(kx1), Yd(370), 11 * fs, 2, quiet);

    // ---- the right column ----
    // The screen, under the live picture: its mode as it is named (1080p@60), then the refresh
    // it runs at now; under them, Refresh Sync - its mode, and in step or why not (cut to the column).
    if (sh->screen_w > 0) {
        const float sf = 10 * fs, y = Yd(138.0f);
        float x = X(khx);
        const std::string mode = sh->screen_mode_hz > 0 ? fmt("%.0fp", sh->screen_h) + fmt("@%.0f", std::round(sh->screen_mode_hz))
                                                        : fmt("%.0fp", sh->screen_h);
        text("SCREEN MODE", x, y, sf, 0, quiet);
        x += tw("SCREEN MODE", sf) + 3 * m;
        text(mode, x, y, sf, 0, ink);
        x += tw(mode, sf) + 10 * m;
        if (sh->screen_hz > 0) {
            text("CURRENT", x, y, sf, 0, quiet);
            text(fmt("%.1f Hz", sh->screen_hz), x + tw("CURRENT", sf) + 3 * m, y, sf, 0, ink);
        }
    }
    if (sh->sync_mode >= 0) {
        const float sf = 10 * fs, y = Yd(149.5f);
        float x = X(khx);
        text("REFRESH SYNC", x, y, sf, 0, quiet);
        x += tw("REFRESH SYNC", sf) + 3 * m;
        const char* mode = sh->sync_name ? sh->sync_name : "";
        text(mode, x, y, sf, 0, ink);
        x += tw(mode, sf) + 10 * m;
        if (sh->sync_mode > 0) {
            std::string st = sh->sync_holding ? "in step" : sh->sync_why ? sh->sync_why : "not in step";
            const float room = X(khx + khw) - x;
            while (st.size() > 4 && tw(st, sf) > room) { st.resize(st.size() - 4); st += "..."; }
            text(st, x, y, sf, 0, sh->sync_holding ? kLime : kAmber);
        }
    }
    text("latency distribution", X(khx), Yd(khy - 4), 11 * fs, 0, quiet);
    {
        uint32_t hm = 1;
        for (int i = 0; i < StatsView::kBins; i++) hm = std::max(hm, v->hist[i]);
        const float bw = khw / float(StatsView::kBins);
        for (int i = 0; i < StatsView::kBins; i++) {
            if (!v->hist[i]) continue;
            const bool tail = float((i + 1) * 2) > sh->p99;
            const float bh = float(v->hist[i]) / float(hm) * khh;
            box(khx + float(i) * bw, khy + khh - bh, bw - 1.0f, bh, tail ? kAmber : data, 0.65f);
        }
        box(khx, khy + khh, khw, 0.8f, quiet, 0.6f);
        for (int ms = 0; ms <= 60; ms += 5) {
            box(khx + float(ms) / 60.0f * khw - 0.5f, khy + khh, 1.0f, ms % 20 ? 3.0f : 5.0f, quiet, 0.6f);
            text(fmt("%.0f", ms), X(khx + float(ms) / 60.0f * khw), Yd(khy + khh + 13), 9.5f * fs, ms == 60 ? 2 : ms == 0 ? 0 : 1, quiet);
        }
        dashed_v(khx + std::min(khw, sh->p50 / 60.0f * khw), khy, khy + khh, 1.2f, 4, 3, data, 1);
        dashed_v(khx + std::min(khw, sh->p99 / 60.0f * khw), khy, khy + khh, 1.2f, 4, 3, kAmber, 1);
    }
    // The slices' timelines and their table, as the VRX Pro's (hud/osd_gallery.cpp):
    // each slice on its own where the pictures are timed slice by slice (the
    // radio's clock), else the slowest slice's stages alone.
    {
        const float bx0 = 474, bx1 = 674;
        const float vf = 8 * fs, tf = 7.5f * fs;
        const float cx[2] = { 572, 652 };
        auto pale_of = [&](int i, float* c) { for (int q = 0; q < 3; q++) c[q] = 0.5f + 0.5f * kStageCol[i][q]; };
        float tz = 0;          // where the timeline starts, ms from row 0's capture (<= 0)
        auto piece = [&](float x, float w, float y, float bh, const float* col, float ms) {
            box(x, y, w, bh, col, 1);
            const std::string b = fmt("%.1f", ms);
            if (ms >= 0.05f && tw(b, vf) / m + 1.0f <= w) text(b, X(x + 0.5f * w), Yd(y + 0.5f * bh + 3.0f), vf, 1, panel);
        };
        // one bar: its start on the timeline, stages, their pale parts, the exposure before it
        auto bar = [&](float y, float bh, float t0, const float* st, const float* wt, float ex, float k) {
            float x = bx0 + (t0 - tz) * k;
            if (ex * k > 0.2f) {
                piece(x - ex * k, ex * k, y, bh, kExpCol, ex);
                box(x - 0.3f, y, 0.6f, bh, panel, 1);
            }
            for (int i = 0; i < StatsFrame::kStages; i++) {
                const bool disp = i == StatsFrame::kStages - 1;
                if (st[i] < 0.05f && !disp) continue;
                const float w = disp ? 0.0f : std::min(wt[i], st[i]);
                float pale[3];
                pale_of(i, pale);
                const float ww = w * k, aw = std::max((st[i] - w) * k, disp ? 1.6f : 0.0f);
                if (ww > 0.2f) piece(x, ww, y, bh, pale, w);
                if (aw > 0.2f) piece(x + ww, aw, y, bh, kStageCol[i], st[i] - w);
                x += ww + aw;
                if (!disp) box(x - 0.3f, y, 0.6f, bh, panel, 1);
            }
        };
        // the screen's vblanks over the bars from v0; dotted where the scan-out is mid screen
        auto vblanks = [&](float v0, float mid, float end, float k, float y, float h) {
            const float P = sh->refresh_ms;
            if (P < 0.5f) return;
            if (mid <= 0 || mid >= P) mid = 0.5f * P;
            const float a0 = v0 - std::floor((v0 - tz) / P) * P;
            for (float t = a0; t <= end + 0.01f; t += P) box(bx0 + (t - tz) * k - 0.2f, y, 0.4f, h, ink, 0.3f);
            for (float t = a0 + mid - (a0 + mid - tz > P ? P : 0); t <= end + 0.01f; t += P)
                for (float d = 0; d < h; d += 2.5f) box(bx0 + (t - tz) * k - 0.2f, y + d, 0.4f, std::min(1.2f, h - d), ink, 0.3f);
            text("| vblank  : mid-screen", X(bx1), Yd(240), 8 * fs, 2, quiet);
        };
        auto axis = [&](float y, float end, float k) {
            box(bx0, y, bx1 - bx0, 0.5f, quiet, 0.6f);
            for (int t = 0; float(t) <= end - tz; t += 5) {
                box(bx0 + t * k - 0.3f, y, 0.6f, t % 10 ? 2.0f : 3.0f, quiet, 0.8f);
                if (t % 10 == 0) text(fmt("%.0f", t), X(bx0 + t * k), Yd(y + 8), tf, t ? 1 : 0, quiet);
            }
            text("ms", X(bx1), Yd(y + 8), tf, 2, quiet);
        };
        // the table: a column per slice given (two at most), each stage, then p50 and p99
        auto table = [&](const SliceStages* q, int nq, const char* h1, const char* h2, const float* p50, const float* p99) {
            const char* hs[2] = { h1, h2 };
            for (int c = 0; c < nq; c++) text(hs[c], X(cx[c]), Yd(306), tf, 2, ink);
            static const char* const kRow[6] = { "Exp", "Read", "Enc", "RF", "Dec", "Disp" };
            for (int r = 0; r < 6; r++) {
                const int i = r >= 2 ? r - 2 : 0;
                const float y = 314 + r * 7.0f;
                float col[3] = { kStageCol[i][0], kStageCol[i][1], kStageCol[i][2] };
                if (r == 0) for (int j = 0; j < 3; j++) col[j] = kExpCol[j];
                if (r == 1) pale_of(0, col);
                box(464, y - 5, 5, 5, col, 1);
                text(kRow[r], X(472), Yd(y), tf, 0, ink);
                for (int c = 0; c < nq; c++) {
                    const float rd = std::min(q[c].enc_read, q[c].enc);
                    const float v[6] = { q[c].exp, rd, q[c].enc - rd, q[c].rf, q[c].dec, q[c].disp };
                    // -- for what the air unit does not say
                    text(r <= 2 && v[r] <= 0.0f ? std::string("--") : fmt("%.1f", v[r]), X(cx[c]), Yd(y), tf, 2, ink);
                }
            }
            box(464, 353, bx1 - 464, 0.5f, quiet, 0.6f);
            static const char* const kTot[2] = { "p50", "p99" };
            for (int r = 0; r < 2; r++) {
                const float y = 360 + r * 7.0f;
                text(kTot[r], X(472), Yd(y), tf, 0, ink);
                for (int c = 0; c < nq; c++) text(fmt("%.1f", r ? p99[c] : p50[c]), X(cx[c]), Yd(y), tf, 2, ink);
            }
        };
        const int ns = sh->nslices >= 2 ? std::min(sh->nslices, kLatSlices) : 0;
        if (ns) {
            float end = 0;
            for (int r = 0; r < ns; r++) {
                const SliceStages& q = sh->sl_p50[r];
                end = std::max(end, q.off + q.enc + q.rf + q.dec + q.disp);
            }
            text("slices timelines", X(464), Yd(240), 11 * fs, 0, quiet);
            for (int r = 0; r < ns; r++) tz = std::min(tz, sh->sl_p50[r].off - sh->sl_p50[r].exp);
            if (end > 0.05f) {
                const float k = (bx1 - bx0) / (end - tz);
                const float step = 36.0f / float(ns), bh = step - 4.0f;
                for (int r = 0; r < ns; r++) {
                    const SliceStages& q = sh->sl_p50[r];
                    const float st[StatsFrame::kStages] = { q.enc, q.rf, q.dec, q.disp };
                    // Enc's pale part is the sensor reading the rows, not a wait
                    const float wt[StatsFrame::kStages] = { q.enc_read, 0, q.dec_wait, q.disp_wait };
                    const float y = 244 + r * step;
                    text(fmt("%.0f", r + 1), X(464), Yd(y + 0.5f * bh + 3.0f), vf, 0, quiet);
                    bar(y, bh, q.off, st, wt, q.exp, k);
                }
                const SliceStages& q0 = sh->sl_p50[0], &qn = sh->sl_p50[ns - 1];
                vblanks(q0.off + q0.enc + q0.rf + q0.dec + q0.disp_wait, qn.disp - qn.disp_wait, end, k, 242, step * ns + 1);
                axis(282, end, k);
                const SliceStages cols[2] = { sh->sl_p50[0], sh->sl_p50[ns - 1] };
                const std::string h2 = fmt("slice %.0f", ns);
                const float p50s[2] = { sh->slice_p50[0], sh->slice_p50[ns - 1] };
                const float p99s[2] = { sh->slice_p99[0], sh->slice_p99[ns - 1] };
                table(cols, 2, "slice 1", h2.c_str(), p50s, p99s);
            }
        } else {
            // Not timed slice by slice: the slowest slice's stages, its Read and Exp as said.
            float st[StatsFrame::kStages], wt[StatsFrame::kStages], tot = 0;
            for (int i = 0; i < StatsFrame::kStages; i++) { st[i] = sh->stage_p50[i]; wt[i] = sh->wait_p50[i]; tot += st[i]; }
            wt[0] = std::min(sh->read_p50, st[0]);
            const float ex = sh->exp_p50;
            tz = -ex;
            text("slice timeline", X(464), Yd(240), 11 * fs, 0, quiet);
            if (tot > 0.05f) {
                const float k = (bx1 - bx0) / (tot - tz);
                bar(250, 16, 0, st, wt, ex, k);
                vblanks(st[0] + st[1] + st[2] + wt[3], 0, tot, k, 248, 20);
                axis(282, tot, k);
                SliceStages one{};
                one.enc = st[0]; one.rf = st[1]; one.dec = st[2]; one.disp = st[3];
                one.dec_wait = wt[2]; one.disp_wait = wt[3];
                one.exp = ex; one.enc_read = wt[0];
                table(&one, 1, "slowest slice", "", &sh->p50, &sh->p99);
                if (st[0] <= 0.0f) text("air unit's part in RF", X(bx1), Yd(328), tf, 2, quiet);
            }
        }
    }
}

}  // namespace kestrel_ui
