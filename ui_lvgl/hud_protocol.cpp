#include "hud_protocol.hpp"
#include "ui/canopy.hpp"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <sys/socket.h>
#include <unistd.h>

namespace kestrel_ui::hud_ipc {
namespace {
constexpr uint32_t magic = 0x4455484b; // KHUD
struct Writer {
    std::vector<uint8_t> out;
    void u(uint64_t value, size_t n) { for (size_t i = 0; i < n; ++i) out.push_back(uint8_t(value >> (8 * i))); }
    void flag(bool value) { u(value, 1); }
    void fraction(float value) {
        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        if (!std::isfinite(value) || value < 0 || value > 1) throw std::runtime_error("Invalid HUD fraction");
        uint32_t bits; std::memcpy(&bits, &value, 4); u(bits, 4);
    }
    void text(const std::string& value) {
        if (value.size() > 128 || value.find('\0') != std::string::npos) throw std::runtime_error("Invalid HUD text");
        u(value.size(), 2); out.insert(out.end(), value.begin(), value.end());
    }
};
struct Reader {
    const std::vector<uint8_t>& in;
    size_t at = 0;
    uint64_t u(size_t n) {
        if (at + n > in.size()) throw std::runtime_error("Truncated HUD packet");
        uint64_t value = 0; for (size_t i = 0; i < n; ++i) value |= uint64_t(in[at++]) << (8 * i); return value;
    }
    bool flag() { const auto v = u(1); if (v > 1) throw std::runtime_error("Invalid HUD flag"); return v; }
    float fraction() {
        const uint32_t bits = uint32_t(u(4)); float v; std::memcpy(&v, &bits, 4);
        if (!std::isfinite(v) || v < 0 || v > 1) throw std::runtime_error("Invalid HUD fraction");
        return v;
    }
    std::string text() {
        const size_t n = u(2);
        if (n > 128 || at + n > in.size()) throw std::runtime_error("Invalid HUD text length");
        std::string value(in.begin() + at, in.begin() + at + n); at += n;
        if (value.find('\0') != std::string::npos) throw std::runtime_error("Invalid HUD text");
        return value;
    }
    void end() { if (at != in.size()) throw std::runtime_error("Trailing HUD fields"); }
};

// The spots' content (ui/canopy_slots.hpp), after everything else: a
// recording made before it has the old fields only (legacy_content).
constexpr uint8_t kContentVersion = 1;
void write_content(Writer& w, const canopy::PanelContent& c) {
    auto small = [&](int v, int max) {
        if (v < 0 || v > max) throw std::runtime_error("Invalid HUD spot");
        w.u(uint32_t(v), 1);
    };
    for (const auto& f : c.figures) {
        w.flag(f.shown); w.flag(f.known); w.text(f.value); w.text(f.unit);
        small(f.alert, 2); w.flag(f.blink); w.flag(f.stale);
    }
    for (const auto& t : c.tracks) {
        w.flag(t.shown); w.text(t.label); w.fraction(std::clamp(t.level, 0.0f, 1.0f));
        small(t.segments, 40); small(int(t.color), 1); small(t.alert, 2); small(t.link_alert, 2);
        w.flag(t.blink); w.flag(t.stale);
    }
    for (const auto& r : c.rows) {
        if (r.parts.size() > 8) throw std::runtime_error("Too many HUD row parts");
        w.flag(r.shown); small(int(r.icon), 3); w.u(r.parts.size(), 1);
        for (const auto& part : r.parts) {
            small(int(part.kind), 2); w.text(part.text); small(int(part.icon), 3);
            small(part.alert, 2); w.u(part.gap, 1);
        }
    }
}
canopy::PanelContent read_content(Reader& r) {
    canopy::PanelContent c;
    auto small = [&](int max) {
        const int v = int(r.u(1));
        if (v > max) throw std::runtime_error("Invalid HUD spot");
        return v;
    };
    for (auto& f : c.figures) {
        f.shown = r.flag(); f.known = r.flag(); f.value = r.text(); f.unit = r.text();
        f.alert = small(2); f.blink = r.flag(); f.stale = r.flag();
    }
    for (auto& t : c.tracks) {
        t.shown = r.flag(); t.label = r.text(); t.level = r.fraction();
        t.segments = small(40); if (!t.segments) throw std::runtime_error("Invalid HUD track");
        t.color = canopy::TrackColor(small(1)); t.alert = small(2); t.link_alert = small(2);
        t.blink = r.flag(); t.stale = r.flag();
    }
    for (auto& row : c.rows) {
        row.shown = r.flag(); row.icon = canopy::RowIcon(small(3));
        const size_t n = r.u(1);
        if (n > 8) throw std::runtime_error("Too many HUD row parts");
        for (size_t i = 0; i < n; ++i) {
            canopy::RowPart part; part.kind = canopy::RowPart::Kind(small(2)); part.text = r.text();
            part.icon = canopy::RowIcon(small(3)); part.alert = small(2); part.gap = uint8_t(r.u(1));
            row.parts.push_back(std::move(part));
        }
    }
    return c;
}
// A recording from before the spots: its fixed fields (the SNR's third
// figure since 2026-12-12), as it drew them (the
// rows' icons are glyphs in their text).
struct LegacyPanel {
    float upper_level = 0, lower_level = 0;
    std::string primary, primary_unit, secondary, secondary_unit, tertiary, tertiary_unit, upper_label, lower_label, detail1, detail2;
    std::string detail1_tail, detail2_tail;
    int detail1_alert = 0, detail2_alert = 0, lower_alert = 0, supply_alert = 0, primary_alert = 0, upper_alert = 0;
};
canopy::PanelContent legacy_content(const LegacyPanel& l, bool left, bool fresh, bool blink) {
    canopy::PanelContent c;
    auto& big = c.figures[0];
    big.shown = true; big.known = !l.primary_unit.empty();
    big.value = l.primary.empty() ? "--" : l.primary; big.unit = l.primary_unit;
    big.alert = left ? l.primary_alert : 0; big.blink = big.alert && blink; big.stale = left && !fresh;
    auto& small = c.figures[1];
    small.shown = small.known = !l.secondary.empty(); small.value = l.secondary; small.unit = l.secondary_unit;
    small.stale = left && !fresh;
    auto& third = c.figures[2];   // the right's SNR (from 2026-12-12)
    third.shown = third.known = !l.tertiary.empty(); third.value = l.tertiary; third.unit = l.tertiary_unit;
    auto& upper = c.tracks[0];
    upper.shown = !l.upper_label.empty(); upper.label = l.upper_label; upper.level = l.upper_level;
    upper.alert = left ? l.upper_alert : 0; upper.blink = upper.alert && blink; upper.stale = left && !fresh;
    auto& lower = c.tracks[1];
    lower.shown = !l.lower_label.empty(); lower.label = l.lower_label; lower.level = l.lower_level;
    lower.color = canopy::TrackColor::Accent; lower.link_alert = l.lower_alert; lower.segments = left ? 20 : 7;
    lower.stale = left && !fresh;
    auto row = [](canopy::Row& r, const std::string& body, int body_alert, const std::string& tail, int tail_alert) {
        for (const auto& [text, alert] : {std::pair{body, body_alert}, std::pair{tail, tail_alert}}) {
            if (text.empty()) continue;
            canopy::RowPart p; p.text = text; p.alert = alert; r.parts.push_back(std::move(p));
        }
        r.shown = !r.parts.empty();
    };
    row(c.rows[0], l.detail1, 0, l.detail1_tail, l.detail1_alert);
    row(c.rows[1], l.detail2, l.detail2_alert, l.detail2_tail, left ? l.supply_alert : 0);
    return c;
}
}
Packet::~Packet() { if (fd >= 0) close(fd); }
size_t Layout::bytes() const { size_t n = 0; for (const auto& r : regions) n += r.bytes(); return n; }
size_t Layout::offset(size_t region) const { size_t n = 0; for (size_t i = 0; i < region; ++i) n += regions.at(i).bytes(); return n; }
void Layout::validate() const {
    if (width < 640 || width > 4096 || height < 360 || height > 2160 || regions.empty() || regions.size() > max_regions)
        throw std::runtime_error("Invalid HUD viewport/layout");
    for (const auto& r : regions) {
        if (!r.width || !r.height || r.x >= width || r.y >= height || uint64_t(r.x) + r.width > width ||
            uint64_t(r.y) + r.height > height || uint32_t(r.role) > uint32_t(Role::Status))
            throw std::runtime_error("Invalid HUD region");
    }
    if (bytes() > size_t(width) * height * 4) throw std::runtime_error("HUD surfaces exceed pixel budget");
}
std::vector<uint8_t> encode(const Layout& layout) {
    layout.validate(); Writer w; w.u(layout.width, 4); w.u(layout.height, 4);
    w.u(1, 4); // ARGB8888, straight alpha, tightly packed width*4-byte stride.
    w.u(2, 4); // Two explicitly leased slots.
    w.u(layout.regions.size(), 4);
    for (const auto& r : layout.regions) { w.u(r.x, 4); w.u(r.y, 4); w.u(r.width, 4); w.u(r.height, 4); w.u(uint32_t(r.role), 4); }
    return w.out;
}
Layout decode_layout(const std::vector<uint8_t>& bytes) {
    Reader r{bytes}; Layout layout; layout.width = uint32_t(r.u(4)); layout.height = uint32_t(r.u(4));
    if (r.u(4) != 1 || r.u(4) != 2) throw std::runtime_error("Unsupported HUD pixel format/slots");
    const auto count = r.u(4); if (!count || count > max_regions) throw std::runtime_error("Invalid HUD region count");
    for (size_t i = 0; i < count; ++i) {
        Region region; region.x = uint32_t(r.u(4)); region.y = uint32_t(r.u(4));
        region.width = uint32_t(r.u(4)); region.height = uint32_t(r.u(4)); region.role = Role(r.u(4)); layout.regions.push_back(region);
    }
    r.end(); layout.validate(); return layout;
}
std::vector<uint8_t> encode(const HudData& data) {
    if(data.text_scale<5 || data.text_scale>20) throw std::runtime_error("Invalid HUD text scale");
    if (data.theme < 0 || data.theme > 255) throw std::runtime_error("Invalid HUD theme");
    Writer w; w.flag(data.enabled); w.flag(data.show_status); w.u(data.theme, 4); w.text(data.status);
    for (const auto& p : data.panels) {
        w.flag(p.visible); w.flag(p.picked); w.flag(p.fresh); w.flag(p.armed); w.flag(p.primary_blink_dim);
        // The spots' old fixed fields (levels and words) stay in place, empty:
        // their content follows at the end (write_content).
        for (float v : {p.shade, p.rule, p.block, p.dim, p.rail_dim, 0.0f, 0.0f, p.state_opacity}) w.fraction(v);
        for (int i = 0; i < 11; ++i) w.text(i == 6 ? p.state : std::string());
    }
    if (data.metrics.size() > 24) throw std::runtime_error("Too many HUD metrics");
    w.flag(data.simulated); w.u(data.metrics.size(), 2);
    uint32_t seen = 0;
    for (const auto& item : data.metrics) {
        const auto id = uint16_t(item.id);
        if (!id || id > uint16_t(HudMetricId::UiCadence) || (seen & (1u << id)) || item.scale.size() > 6)
            throw std::runtime_error("Invalid/duplicate HUD metric");
        seen |= 1u << id; w.u(id, 2); w.flag(item.valid); w.flag(item.metered); w.fraction(item.level);
        w.text(item.label); w.text(item.value); w.text(item.unit); w.u(item.scale.size(), 1);
        for (const auto& label : item.scale) w.text(label);
    }
    w.u(data.text_scale,1);
    for (const auto& p : data.panels) {
        w.text({}); w.text({}); w.text(p.rec_failed); w.text(p.state_old);
        w.flag(p.recording); w.flag(p.rec_dot); w.flag(p.wifi); w.flag(p.debug);
        // The arm wipe's front, over the frame (-kBleed..kFrameEnd, ui/canopy.hpp).
        w.fraction(std::clamp((p.arm_front + canopy::kBleed) / (canopy::kFrameEnd + canopy::kBleed), 0.0f, 1.0f));
        for (int alert : {0, 0, 0, 0, 0, 0, p.state_alert}) {
            if (alert < 0 || alert > 2) throw std::runtime_error("Invalid HUD alert");
            w.u(alert,1);
        }
    }
    // ARENA, last: a recording made before it decodes without (decode_data).
    if (data.arena_style < 0 || data.arena_style > 2) throw std::runtime_error("Invalid HUD arena style");
    w.u(data.arena_style, 1);
    if (data.arena_style) for (const auto& p : data.arena_panels) {
        if (p.bars.size() > 4 || p.rows.size() > 8) throw std::runtime_error("Too many HUD arena rows");
        auto rgb = [&](const arena::Rgb& c) { for (float v : c) w.fraction(v); };
        w.u(p.bars.size(), 1);
        for (const auto& b : p.bars) {
            if (b.parts.size() > 6) throw std::runtime_error("Too many HUD arena bar parts");
            w.fraction(b.y); w.fraction(b.height); w.u(b.parts.size(), 1);
            for (const auto& part : b.parts) { w.fraction(part.value); rgb(part.rgb); }
        }
        w.u(p.rows.size(), 1);
        for (const auto& r : p.rows) {
            w.fraction(r.y); w.fraction(r.size);
            w.text(r.text.text); rgb(r.text.rgb); w.text(r.lead.text); rgb(r.lead.rgb);
        }
    }
    w.u(kContentVersion, 1);
    for (const auto& p : data.panels) write_content(w, p.content);
    return w.out;
}
size_t spots_bytes(const HudData& data) {
    Writer w; w.u(kContentVersion, 1);
    for (const auto& p : data.panels) write_content(w, p.content);
    return w.out.size();
}
static HudData decode_data_new(const std::vector<uint8_t>& bytes) {
    Reader r{bytes}; HudData data; data.enabled = r.flag(); data.show_status = r.flag();
    data.theme = int(r.u(4)); if (data.theme < 0 || data.theme > 255) throw std::runtime_error("Invalid HUD theme");
    data.status = r.text();
    std::array<LegacyPanel, 2> legacy;
    for (int side = 0; side < 2; ++side) {
        auto& p = data.panels[side]; auto& l = legacy[side];
        p.visible = r.flag(); p.picked = r.flag(); p.fresh = r.flag(); p.armed = r.flag(); p.primary_blink_dim = r.flag();
        for (auto* v : {&p.shade, &p.rule, &p.block, &p.dim, &p.rail_dim, &l.upper_level, &l.lower_level, &p.state_opacity}) *v = r.fraction();
        for (auto* s : {&l.primary, &l.primary_unit, &l.secondary, &l.secondary_unit, &l.tertiary, &l.tertiary_unit, &p.state, &l.upper_label, &l.lower_label, &l.detail1, &l.detail2}) *s = r.text();
    }
    data.simulated = r.flag(); const size_t count = r.u(2);
    if (count > 24) throw std::runtime_error("Too many HUD metrics");
    uint32_t seen = 0;
    for (size_t i = 0; i < count; ++i) {
        HudMetric item; const auto id = r.u(2);
        if (!id || id > uint16_t(HudMetricId::UiCadence) || (seen & (1u << id))) throw std::runtime_error("Invalid/duplicate HUD metric");
        seen |= 1u << id; item.id = HudMetricId(id); item.valid = r.flag(); item.metered = r.flag(); item.level = r.fraction();
        item.label = r.text(); item.value = r.text(); item.unit = r.text(); const size_t labels = r.u(1);
        if (labels > 6) throw std::runtime_error("Too many HUD scale labels");
        for (size_t j = 0; j < labels; ++j) item.scale.push_back(r.text());
        data.metrics.push_back(std::move(item));
    }
    data.text_scale=int(r.u(1));
    if(data.text_scale<5 || data.text_scale>20) throw std::runtime_error("Invalid HUD text scale");
    for (int side = 0; side < 2; ++side) {
        auto& p = data.panels[side]; auto& l = legacy[side];
        for (auto* text : {&l.detail1_tail, &l.detail2_tail, &p.rec_failed, &p.state_old}) *text = r.text();
        p.recording = r.flag(); p.rec_dot = r.flag(); p.wifi = r.flag(); p.debug = r.flag();
        p.arm_front = r.fraction() * (canopy::kFrameEnd + canopy::kBleed) - canopy::kBleed;
        for (auto* alert : {&l.detail1_alert, &l.detail2_alert, &l.lower_alert, &l.supply_alert, &l.primary_alert, &l.upper_alert, &p.state_alert}) {
            *alert = int(r.u(1));
            if (*alert > 2) throw std::runtime_error("Invalid HUD alert");
        }
    }
    if (r.at < bytes.size()) {
        data.arena_style = int(r.u(1));
        if (data.arena_style > 2) throw std::runtime_error("Invalid HUD arena style");
        if (data.arena_style) for (auto& p : data.arena_panels) {
            auto rgb = [&](arena::Rgb& c) { for (float& v : c) v = r.fraction(); };
            const size_t bars = r.u(1);
            if (bars > 4) throw std::runtime_error("Too many HUD arena bars");
            for (size_t i = 0; i < bars; ++i) {
                arena::Bar b; b.y = r.fraction(); b.height = r.fraction();
                const size_t parts = r.u(1);
                if (parts > 6) throw std::runtime_error("Too many HUD arena bar parts");
                for (size_t j = 0; j < parts; ++j) { arena::Part part; part.value = r.fraction(); rgb(part.rgb); b.parts.push_back(part); }
                p.bars.push_back(std::move(b));
            }
            const size_t rows = r.u(1);
            if (rows > 8) throw std::runtime_error("Too many HUD arena rows");
            for (size_t i = 0; i < rows; ++i) {
                arena::Row row; row.y = r.fraction(); row.size = r.fraction();
                row.text.text = r.text(); rgb(row.text.rgb); row.lead.text = r.text(); rgb(row.lead.rgb);
                p.rows.push_back(std::move(row));
            }
        }
    }
    if (r.at < bytes.size()) {
        if (r.u(1) != kContentVersion) throw std::runtime_error("Unsupported HUD spots");
        for (auto& p : data.panels) p.content = read_content(r);
    } else
        for (int side = 0; side < 2; ++side)
            data.panels[side].content = legacy_content(legacy[side], side == 0, data.panels[side].fresh, data.panels[side].primary_blink_dim);
    r.end(); return data;
}
// CX10 r69: recordings made by the pre-rebase runtime (ac54934 zh) store
// hud_v1 in the old panel layout (detail1_quiet flag; tail texts are
// detail1_tail/detail2_tail/recording; 4 alerts; no arena). Upstream
// decode rejects them, so gallery playback showed HUD unavailable.
// Fall back to the old layout and map fields onto the new panels.
static HudData decode_data_legacy(const std::vector<uint8_t>& bytes) {
    Reader r{bytes}; HudData data; data.enabled = r.flag(); (void)r.flag(); data.show_status = r.flag();
    data.theme = int(r.u(4)); if (data.theme < 0 || data.theme > 255) throw std::runtime_error("Invalid HUD theme");
    data.status = r.text();
    std::array<LegacyPanel, 2> legacy;
    for (int side = 0; side < 2; ++side) {
        auto& p = data.panels[side]; auto& l = legacy[side];
        p.visible = r.flag(); p.picked = r.flag(); p.fresh = r.flag(); p.armed = r.flag(); p.primary_blink_dim = r.flag();
        for (auto* v : {&p.shade, &p.rule, &p.block, &p.dim, &p.rail_dim, &l.upper_level, &l.lower_level, &p.state_opacity}) *v = r.fraction();
        for (auto* s : {&l.primary, &l.primary_unit, &l.secondary, &l.secondary_unit, &p.state, &l.upper_label, &l.lower_label, &l.detail1, &l.detail2}) *s = r.text();
    }
    data.simulated = r.flag(); const size_t count = r.u(2);
    if (count > 24) throw std::runtime_error("Too many HUD metrics");
    uint32_t seen = 0;
    for (size_t i = 0; i < count; ++i) {
        HudMetric item; const auto id = r.u(2);
        if (!id || id > uint16_t(HudMetricId::UiCadence) || (seen & (1u << id))) throw std::runtime_error("Invalid/duplicate HUD metric");
        seen |= 1u << id; item.id = HudMetricId(id); item.valid = r.flag(); item.metered = r.flag(); item.level = r.fraction();
        item.label = r.text(); item.value = r.text(); item.unit = r.text(); const size_t labels = r.u(1);
        if (labels > 6) throw std::runtime_error("Too many HUD scale labels");
        for (size_t j = 0; j < labels; ++j) item.scale.push_back(r.text());
        data.metrics.push_back(std::move(item));
    }
    data.text_scale=int(r.u(1));
    if(data.text_scale<5 || data.text_scale>20) throw std::runtime_error("Invalid HUD text scale");
    for (int side = 0; side < 2; ++side) {
        auto& p = data.panels[side]; auto& l = legacy[side];
        l.detail1_tail = r.text(); l.detail2_tail = r.text(); p.rec_failed = r.text();
        for (auto* alert : {&l.detail1_alert, &l.detail2_alert, &l.lower_alert, &l.supply_alert}) {
            *alert = int(r.u(1));
            if (*alert > 2) throw std::runtime_error("Invalid HUD alert");
        }
    }
    for (int side = 0; side < 2; ++side)
        data.panels[side].content = legacy_content(legacy[side], side == 0, data.panels[side].fresh, data.panels[side].primary_blink_dim);
    r.end(); return data;
}
HudData decode_data(const std::vector<uint8_t>& bytes) {
    try { return decode_data_new(bytes); }
    catch (const std::exception&) { return decode_data_legacy(bytes); }
}

Rect unite(const Rect& a, const Rect& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const uint32_t x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.x + a.width, b.x + b.width) - x, std::max(a.y + a.height, b.y + b.height) - y};
}
Rect changed_area(const uint8_t* a, const uint8_t* b, uint32_t width, uint32_t height) {
    const size_t stride = size_t(width) * 4;
    uint32_t top = height, bottom = 0, left = width, right = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* p = a + y * stride; const uint8_t* q = b + y * stride;
        if (!std::memcmp(p, q, stride)) continue;
        top = std::min(top, y); bottom = y;
        uint32_t x0 = 0, x1 = width - 1;
        while (x0 < left && !std::memcmp(p + x0 * 4, q + x0 * 4, 4)) ++x0;
        while (x1 > right && x1 > x0 && !std::memcmp(p + x1 * 4, q + x1 * 4, 4)) --x1;
        left = std::min(left, x0); right = std::max(right, x1);
    }
    if (top == height) return {};
    return {left, top, right - left + 1, bottom - top + 1};
}
std::vector<uint8_t> encode(const Frame& frame) {
    if (frame.slot > 1) throw std::runtime_error("Invalid HUD frame slot");
    Writer w; w.u(frame.slot, 4); w.u(frame.render_us, 8); w.u(frame.cache_bytes, 8); w.u(frame.rasters, 8); w.u(frame.changed_regions, 4);
    for (const auto& d : frame.damage) { w.u(d.x, 4); w.u(d.y, 4); w.u(d.width, 4); w.u(d.height, 4); }
    return w.out;
}
Frame decode_frame(const std::vector<uint8_t>& bytes) {
    Reader r{bytes}; Frame f; f.slot = uint32_t(r.u(4)); f.render_us = r.u(8); f.cache_bytes = r.u(8); f.rasters = r.u(8); f.changed_regions = uint32_t(r.u(4));
    // (A release carries no damage.)
    if (r.at < bytes.size())
        for (auto& d : f.damage) { d.x = uint32_t(r.u(4)); d.y = uint32_t(r.u(4)); d.width = uint32_t(r.u(4)); d.height = uint32_t(r.u(4)); }
    r.end(); if (f.slot > 1) throw std::runtime_error("Invalid HUD frame slot"); return f;
}
bool send(int socket, Type type, uint64_t sequence, const std::vector<uint8_t>& payload, int fd) {
    Writer w; w.u(magic, 4); w.u(5, 2); w.u(uint16_t(type), 2); w.u(sequence, 8);
    w.out.insert(w.out.end(), payload.begin(), payload.end());
    if (w.out.size() > max_packet) throw std::runtime_error("Oversized HUD packet");
    iovec io{w.out.data(), w.out.size()}; msghdr msg{}; msg.msg_iov = &io; msg.msg_iovlen = 1;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    if (fd >= 0) {
        msg.msg_control = control; msg.msg_controllen = sizeof(control);
        auto* c = CMSG_FIRSTHDR(&msg); c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS; c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &fd, sizeof(fd));
    }
    const ssize_t n = sendmsg(socket, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
    if (n != ssize_t(w.out.size())) throw std::runtime_error("HUD IPC send failed");
    return true;
}
bool receive(int socket, Packet& packet) {
    uint8_t buffer[max_packet]; iovec io{buffer, sizeof(buffer)}; msghdr msg{}; msg.msg_iov = &io; msg.msg_iovlen = 1;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * 4)]{}; msg.msg_control = control; msg.msg_controllen = sizeof(control);
    const ssize_t n = recvmsg(socket, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
    if (n <= 0) throw std::runtime_error("HUD IPC disconnected");
    std::vector<int> fds;
    for (auto* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(0)) {
            const size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            const auto* values = reinterpret_cast<const int*>(CMSG_DATA(c));
            fds.insert(fds.end(), values, values + count);
        }
    }
    if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC) || fds.size() > 1) {
        for (int fd : fds) close(fd);
        throw std::runtime_error("Truncated/extra-fd HUD packet");
    }
    if (!fds.empty()) packet.fd = fds[0];
    packet.payload.assign(buffer, buffer + n); Reader r{packet.payload};
    if (r.u(4) != magic || r.u(2) != 5) throw std::runtime_error("Unsupported HUD protocol");
    const auto type = r.u(2); if (type < 1 || type > 5) throw std::runtime_error("Invalid HUD message type");
    packet.type = Type(type); packet.sequence = r.u(8);
    packet.payload.erase(packet.payload.begin(), packet.payload.begin() + r.at); return true;
}
} // namespace kestrel_ui::hud_ipc
