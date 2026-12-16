#include "ui/arena.hpp"
#include "system/air/power.hpp"
#include "system/gnd/radio.hpp"
#include <algorithm>
#include <cstdio>

namespace kestrel_ui::arena {
namespace {
constexpr Rgb kAmber{1.0f, 0.75f, 0.20f};     // a mode flag: IDLE, STANDBY
constexpr Rgb kWarnYellow{1.0f, 0.8f, 0.0f};
constexpr Rgb kRed{0.9f, 0.2f, 0.2f};
Rgb times(Rgb c, float k) { return {c[0] * k, c[1] * k, c[2] * k}; }
Rgb grey(float k) { return {k, k, k}; }
template <typename... A> std::string format(const char* f, A... a) {
    char text[128]; std::snprintf(text, sizeof(text), f, a...); return text;
}
// The link's colour for a level: cyan, then yellow, then red.
Rgb level_rgb(float v, const Palette& p) { return v > 0.6f ? p.data : v > 0.35f ? kWarnYellow : kRed; }

Panel left(const Input& in, const Palette& p) {
    Panel out;
    // Grey without video, as the right panel is without a link.
    const float dim = in.video_active ? 1.0f : 0.5f;
    // The health bar: each stage's share of 50 ms, only from a real
    // breakdown (no invented profile while there is none).
    constexpr float kMaxMs = 50.0f;
    Bar bar{0, 0.04f, {}};
    const float total = in.bar_ms[0] + in.bar_ms[1] + in.bar_ms[2] + in.bar_ms[3];
    const Rgb stage[4] = {p.data, {0.012f, 0.808f, 0.643f}, {0.918f, 0.769f, 0.208f}, {0.9f, 0.2f, 0.2f}};
    for (int i = 0; i < 4; ++i)
        bar.parts.push_back({total > 0.1f ? in.bar_ms[i] / kMaxMs : 0.0f, times(stage[i], dim)});
    out.bars.push_back(bar);
    // Rows rise from the bar: y is each one's bottom.
    float y = 0.07f;
    // With the air delay measured the whole way, capture to scan-out; else
    // arrival to vblank only, and labelled so.
    const char* label = in.to_scanout ? "延遲（至掃描輸出）" : "延遲（地面端）";
    std::string latency;
    if (in.video_active && in.latency_ms > 0) {
        latency = format("%s: %.1fms", label, in.latency_ms);
        if (in.have_latency_max) latency += format(" | MAX: %.1fms", in.latency_max_ms);
    } else if (in.video_active) {
        latency = in.have_latency_max ? "延遲（地面端）: -- | MAX: --" : format("%s: --", label);
    } else {
        latency = in.have_latency_max ? "延遲（地面端）: 0.0ms | MAX: 0.0ms" : format("%s: --", label);
    }
    out.rows.push_back({y, 0.07f, {latency, grey(dim)}, {}});
    y += 0.085f;
    // FULL: the stages measured, greyer: diagnostics.
    if (in.full && in.have_breakdown) {
        std::string text;
        if (!in.have_stages) text = in.video_active && in.have_air && in.latency_ms > 0 ?
            format("[天空:%.1f, 地面:%.1f]", in.air_ms, std::max(0.0f, in.latency_ms - in.air_ms)) : std::string();
        else if (!in.video_active) text = "[dec:0.0, disp:0.0]  (地面)";
        else if (in.have_air) text = format("[air:%.1f, dec:%.1f, disp:%.1f]", in.air_ms, in.dec_ms, in.disp_ms);
        else text = format("[dec:%.1f, disp:%.1f]  (地面)", in.dec_ms, in.disp_ms);
        if (!text.empty()) {
            out.rows.push_back({y, 0.058f, {text, grey(dim * 0.8f)}, {}});
            y += 0.09f;
        }
    }
    // What the link is delivering.
    out.rows.push_back({y, 0.07f, {in.video_active ? format("%dx%d | %d FPS | %.1f Mbps", in.width, in.height, in.fps, in.mbps)
                                                   : std::string("- | 0 FPS | 0.0 Mbps"), grey(dim)}, {}});
    // REC is not a row here: each engine draws it once, at the bottom centre,
    // in every HUD style (hud/hud_strip.cpp, ui_lvgl/view.cpp).
    return out;
}

Panel right(const Input& in, const Palette& p) {
    Panel out;
    const float dim = in.connected ? 1.0f : 0.5f;
    const int r = rung(in.rx_mcs);
    // The gauge: the MCS rung on top, the health as a thin strip under it -
    // what the link is doing over what it is about to do. The strip wears the
    // live colour, fixed, so the two read apart at a glance.
    constexpr float kGauge = 0.045f, kThin = kGauge * 0.26f, kGap = kGauge * 0.14f, kMain = kGauge - kThin - kGap;
    if (in.connected) {
        const float level = rung_level(r);
        out.bars.push_back({kThin + kGap, kMain, {{level, times(level_rgb(level, p), dim)}}});
        out.bars.push_back({0, kThin, {{in.quality, times(p.live, dim)}}});
    } else {
        out.bars.push_back({kThin + kGap, kMain, {{1.0f, times(kAmber, dim)}}});
    }
    float y = kGauge + 0.03f;
    constexpr float kStep = 0.085f;
    const std::string power = in.power.empty() ? "--" : in.power;
    if (in.connected) {
        // The health in figures, and its margin above the downshift threshold
        // for the rung the radio is on: how much before the bitrate steps down.
        const float health = in.quality * 100.0f;
        std::string text = format("LINK %d%%", int(health + 0.5f));
        if (in.have_snr) text += format("  %+.1f dB", r >= 0 ? in.snr - kMcsDownDb[r] : 0.0f);
        // Two rows below at ARENA: the power rides here.
        if (!in.full) text += "  " + power;
        Row row{y, 0.07f, {text, times(level_rgb(health / 100.0f, p), dim)}, {}};
        // The VTX's own standby, a mode flag beside the figure.
        if (in.standby) row.lead = {"STANDBY | ", kAmber};
        out.rows.push_back(row);
    } else {
        out.rows.push_back({y, 0.07f, {"LINK 0%", grey(dim)}, {"IDLE | ", times(kAmber, dim)}});
    }
    y += kStep;
    if (in.full && in.have_snr) {
        out.rows.push_back({y, 0.07f, {format("SNR: %.1f dB  PWR: %s", in.snr, power.c_str()), grey(dim)}, {}});
        y += kStep;
    }
    // fec_error is the pre-FEC error ratio: success is its complement.
    if (in.full && (in.have_gains || in.have_fec)) {
        std::string text;
        if (in.have_gains) text = format("Gain: %d/%d", in.gains_cur, in.gains_max);
        if (in.have_fec) text += format("%sLDPC: %.2f%%", text.empty() ? "" : "  ",
                                        std::clamp(1.0f - in.fec_error, 0.0f, 1.0f) * 100.0f);
        out.rows.push_back({y, 0.07f, {text, grey(dim)}, {}});
        y += kStep;
    }
    // How hard the radio works and what it gets for it: at every level.
    std::string mcs = in.rx_mcs < 0 ? std::string("RX MCS-") : format("RX MCS%d", ar_mcs_label(in.rx_mcs));
    if (in.have_rate) mcs += format("  %.2f Mbps", in.rx_mbps);
    out.rows.push_back({y, 0.07f, {mcs, grey(dim)}, {}});
    y += kStep;
    if (in.full && in.have_band) {
        out.rows.push_back({y, 0.07f, {in.freq_mhz > 0 ? format("%d MHz  BW: %s MHz", in.freq_mhz, gnd::bw_step_label(in.bw_step))
                                                       : format("BW: %s MHz", gnd::bw_step_label(in.bw_step)), grey(dim)}, {}});
    }
    return out;
}
} // namespace

int rung(int rx_mcs) {
    int r = -1;
    for (int i = 0; i < kMcsRungs; ++i) if (rx_mcs >= kMcsLadder[i]) r = i;
    return r;
}
float rung_level(int r) { return r < 0 ? 0.0f : float(r + 1) / float(kMcsRungs); }
float link_quality(int r, float snr_db, float fec_error) {
    if (r < 0) return 0;
    const float margin = std::clamp((snr_db - kMcsDownDb[r]) / 6.0f, 0.0f, 1.0f);
    const float ldpc = 1.0f - std::clamp((fec_error - 0.10f) / 0.40f, 0.0f, 1.0f);
    return std::min(margin, ldpc);
}
std::vector<int> segments(const Bar& bar, int total) {
    // As stacked_bar counts them, rounding included: past the end, every
    // part is cut in proportion.
    std::vector<int> c;
    int sum = 0;
    for (const auto& p : bar.parts) { c.push_back(int(p.value * total)); sum += c.back(); }
    if (sum > total) {
        const float k = float(total) / sum;
        for (int& n : c) n = int(n * k);
    }
    return c;
}
View view(const Input& in, const Palette& p) { return {left(in, p), right(in, p)}; }
} // namespace kestrel_ui::arena
