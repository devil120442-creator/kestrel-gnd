#include "hud_changes.hpp"

namespace kestrel_ui {
void hud_changes(const HudData& o, const HudData& d, std::map<std::string, uint32_t>& why) {
    const size_t before = why.size(); uint32_t total = 0; for (auto& kv : why) total += kv.second;
    auto bump = [&](const std::string& k) { ++why[k]; };
    if (o.status != d.status) bump("status");
    if (o.theme != d.theme || o.enabled != d.enabled || o.show_status != d.show_status || o.text_scale != d.text_scale) bump("setup");
    for (int i = 0; i < 2; ++i) {
        const auto& a = o.panels[i]; const auto& b = d.panels[i]; const std::string n = i ? "R " : "L ";
        if (a.visible != b.visible || a.picked != b.picked || a.fresh != b.fresh || a.armed != b.armed) bump(n + "panel");
        if (a.shade != b.shade || a.rule != b.rule || a.block != b.block || a.dim != b.dim || a.rail_dim != b.rail_dim ||
            a.state_opacity != b.state_opacity || a.arm_front != b.arm_front) bump(n + "animation");
        if (a.state != b.state || a.state_old != b.state_old) bump(n + "state word");
        if (a.recording != b.recording || a.rec_dot != b.rec_dot || a.rec_direct != b.rec_direct || a.rec_failed != b.rec_failed) bump(n + "REC");
        if (a.wifi != b.wifi || a.debug != b.debug) bump(n + "icons");
        if (a.state_alert != b.state_alert || a.primary_blink_dim != b.primary_blink_dim) bump(n + "alert blink");
        for (size_t k = 0; k < a.content.figures.size(); ++k) {
            const auto& x = a.content.figures[k]; const auto& y = b.content.figures[k];
            if (x.shown != y.shown || x.known != y.known || x.value != y.value || x.unit != y.unit || x.alert != y.alert || x.blink != y.blink || x.stale != y.stale)
                bump(n + "figure " + (y.unit.empty() ? std::to_string(k) : y.unit));
        }
        for (size_t k = 0; k < a.content.tracks.size(); ++k) {
            const auto& x = a.content.tracks[k]; const auto& y = b.content.tracks[k];
            const bool lit = int(x.level * x.segments + 0.5f) != int(y.level * y.segments + 0.5f);
            if (lit || x.shown != y.shown || x.label != y.label || x.alert != y.alert || x.link_alert != y.link_alert || x.blink != y.blink || x.stale != y.stale || x.color != y.color)
                bump(n + (y.label.empty() ? "bar " + std::to_string(k) : y.label) + " bar");
        }
        for (size_t k = 0; k < a.content.rows.size(); ++k) {
            const auto& x = a.content.rows[k]; const auto& y = b.content.rows[k];
            bool same = x.shown == y.shown && x.icon == y.icon && x.parts.size() == y.parts.size();
            for (size_t q = 0; same && q < x.parts.size(); ++q)
                same = x.parts[q].text == y.parts[q].text && x.parts[q].alert == y.parts[q].alert && x.parts[q].kind == y.parts[q].kind;
            if (!same) bump(n + "row " + std::to_string(k));
        }
    }
    for (const auto& m : d.metrics) {
        const auto* x = o.metric(m.id);
        if (!x || x->value != m.value || x->valid != m.valid || x->unit != m.unit) bump(m.label + " value");
        else if (x->level != m.level) bump(m.label + " level");
    }
    if (o.metrics.size() != d.metrics.size()) bump("metrics");
    uint32_t after = 0; for (auto& kv : why) after += kv.second;
    if (why.size() == before && after == total) bump("other");
}
}  // namespace kestrel_ui
