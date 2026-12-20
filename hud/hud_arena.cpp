// The ARENA HUD: a panel on each side, latency and the video on the left, the
// link on the right (HUD > HUD Style ARENA, ARENA FULL). What the panels say
// is every receiver's (ui/arena.hpp): this fills it in from the VRX Pro's own
// readings and draws it.
#include "hud/osd_detail.hpp"
#include "hud/frame_clip.hpp"
#include "ui/arena.hpp"

namespace {
// Every row of a panel, from its first bar up: y and size are at UI scale 1.
// Right-aligned rows put their lead (a mode flag) before the text, measured.
void draw_rows(render::Canvas& canvas, const kestrel_ui::arena::Panel& panel, float x, float y0, float s, bool right) {
    for (const auto& row : panel.rows) {
        const float y = y0 + row.y * s, size = row.size * s;
        const auto& t = row.text;
        canvas.text(t.text.c_str(), x, y, size, right, t.rgb[0], t.rgb[1], t.rgb[2]);
        if (!row.lead.text.empty()) {
            const float w = canvas.text_width(t.text.c_str(), size);
            const auto& l = row.lead;
            canvas.text(l.text.c_str(), right ? x - w : x + w, y, size, right, l.rgb[0], l.rgb[1], l.rgb[2]);
        }
    }
}
void draw_bars(render::Canvas& canvas, const kestrel_ui::arena::Panel& panel, float x, float y0, float s, bool right) {
    for (const auto& bar : panel.bars) {
        float v[6] = {}; kestrel_ui::arena::Rgb c[6] = {};
        for (size_t i = 0; i < bar.parts.size() && i < 6; ++i) { v[i] = bar.parts[i].value; c[i] = bar.parts[i].rgb; }
        canvas.stacked_bar(x, y0 + bar.y * s, kestrel_ui::arena::kBarWidth * s, bar.height * s, 0.0f, right,
                           v[0], c[0][0], c[0][1], c[0][2], v[1], c[1][0], c[1][1], c[1][2],
                           v[2], c[2][0], c[2][1], c[2][2], v[3], c[3][0], c[3][1], c[3][2],
                           v[4], c[4][0], c[4][1], c[4][2], v[5], c[5][0], c[5][1], c[5][2]);
    }
}
}

// What the VRX Pro knows, in the arena's words.
kestrel_ui::arena::View OSD::arena_view(Frame& f) {
    kestrel_ui::arena::Input in;
    const auto& link = f.link_copy;
    in.full = f.hud_verbose;
    in.video_active = f.video_active;
    in.width = f.v_width; in.height = f.v_height; in.fps = f.cur_fps;
    in.mbps = f.video_active ? f.v_bw : 0.0f;
    // lat_avg/lat_max read 0 with no measurement: shown as "--", never made up.
    in.latency_ms = f.lat_avg; in.latency_max_ms = f.lat_max;
    // With the air delay measured (the AR8030 path: see air_delay_for) this is
    // the slowest slice's, from its first row's capture to the scan-out
    // lighting that row (Renderer::update_stats); without it, arrival to vblank.
    in.to_scanout = air_delay_valid;
    if (f.have_latency_frame) {
        const auto& l = f.last_latency_frame;
        in.bar_ms = {l.processing_ms, l.net_ms, l.dec_ms, l.disp_ms};
    }
    // Only components with a live producer. The air unit's own encode/RF
    // timings are not recoverable from the AR8030 link (the baseband SDK has
    // no delay field, the sky telemetry frame carries none, and stock's own
    // debug OSD shows "S: 0,0,0" here); "air" is capture stamp to the first
    // slice's arrival, and dec includes the slices' arrival.
    in.have_breakdown = true;
    in.have_air = air_delay_valid;
    in.air_ms = air_delay_ms.load();
    in.dec_ms = osd_vars.decoding_latency_avg; in.disp_ms = osd_vars.display_latency_avg;
    // Driven straight off DvrRecorder (measure_link).
    in.connected = f.connected;
    in.rx_mcs = link.rx_mcs_val;
    in.quality = f.quality;
    in.have_snr = in.have_gains = in.have_fec = in.have_rate = in.have_band = true;
    in.snr = link.snr;
    // The radio answers in dBm; shown in mW, as the menu speaks. In standby
    // the level is the one asked for, not necessarily the output
    // (vtx_power_text words that).
    char pw[24]; air_pwr_text(link, pw, sizeof(pw)); in.power = pw;
    // vtx_low_power (cmd 0x05 bytes 29-30), not air_standby: that only
    // echoes the Auto Standby setting.
    in.standby = vtx_low_power;
    in.gains_cur = link.gains_cur; in.gains_max = link.gains_max;
    // The pre-FEC codeword error ratio (reported x10000, scaled on receive).
    in.fec_error = link.fec_error;
    in.rx_mbps = link.rx_data_rate_kbps / 1000.0f;
    // tx_freq only: rx_status reports 2100 MHz on this radio.
    in.freq_mhz = link.tx_freq; in.bw_step = link.bw_step;
    return kestrel_ui::arena::view(in, {{f.cyan_r, f.cyan_g, f.cyan_b}, {f.neon_r, f.neon_g, f.neon_b}});
}

void OSD::draw_arena_left(Frame& f) {
    const float s = f.s;
    // --- PANEL LAYOUT VARS ---
    f.panel_width = kestrel_ui::arena::kPanelWidth * s;
    f.panel_height = kestrel_ui::arena::kPanelHeight * s;
    f.slant_offset_x = 0.30f;
    f.slant_offset_y = 0.15f;
    f.bx = -f.frustum_w + f.hud_margin_l + f.slant_offset_x;
    f.rx = f.frustum_w - f.hud_margin_r - f.panel_width - f.slant_offset_x;
    f.bg_bx = -f.frustum_w;
    f.bg_rx = f.frustum_w - f.panel_width - 0.05f * s;
    f.panel_bottom_y = -f.frustum_h;
    f.content_margin = 2.0f * f.hud_margin_l;
    f.bar_h_offset = 0.02f * s + 0.02f * s;
    if (!f.legacy_panels) return;
    f.arena = arena_view(f);
    const float y0 = -f.frustum_h + f.content_margin + f.slant_offset_y + f.bar_h_offset;

    // --- BOTTOM LEFT: Health-Bar Latency & Stats ---
    // HUD Inset: the panel's ground, past the screen's edge on purpose, cut at
    // the HUD's edge instead (hud/frame_clip.hpp), as on the AR9311s.
    hud::EdgeClip edge{f.edges};
    hud::picture_clip(dev.get(), f.screen_w, f.screen_h, edge);
    const hud::FrameClip<hud::EdgeClip> frame_clip(*canvas_, edge);
    canvas_->set_transform(f.mvp_l);
    // 0.95, not 0.8: over a bright FPV feed the wing panels washed out. Their
    // gradient still fades towards the screen edge, so this raises the strong
    // end rather than flattening the look.
    canvas_->hex_panel(f.bg_bx, f.panel_bottom_y, f.panel_width, f.panel_height, 0.95f, f.bg_r, f.bg_g, f.bg_b, true);
    const float x = f.bx + f.hud_margin_l;
    draw_bars(*canvas_, f.arena.left, x, y0, s, false);
    draw_rows(*canvas_, f.arena.left, x, y0, s, false);
}

void OSD::draw_arena_right(Frame& f) {
    if (!f.legacy_panels) return;
    const float s = f.s;
    const float y0 = -f.frustum_h + f.content_margin + f.slant_offset_y + f.bar_h_offset;
    const float outer_x = f.rx + f.panel_width - f.hud_margin_r;

    // --- BOTTOM RIGHT: AR803x RF Link Stats ---
    hud::EdgeClip edge{f.edges};
    hud::picture_clip(dev.get(), f.screen_w, f.screen_h, edge);
    const hud::FrameClip<hud::EdgeClip> frame_clip(*canvas_, edge);
    canvas_->set_transform(f.mvp_r);
    canvas_->hex_panel(f.bg_rx, f.panel_bottom_y, f.panel_width, f.panel_height, 0.95f, f.bg_r, f.bg_g, f.bg_b, true);
    draw_bars(*canvas_, f.arena.right, outer_x - kestrel_ui::arena::kBarWidth * s, y0, s, true);
    draw_rows(*canvas_, f.arena.right, outer_x, y0, s, true);
}
