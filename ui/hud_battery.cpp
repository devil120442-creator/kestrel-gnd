#include "ui/hud_battery.hpp"
#include "ui/canopy.hpp"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace kestrel_ui {
float cell_level(float cell_v) {
    return cell_v > 2.5f ? std::clamp((cell_v - 3.3f) / 0.9f, 0.0f, 1.0f) : 0.0f;
}

void CellSag::update(uint64_t now, bool linked, bool have, float cell_v) {
    if (!linked) { avg_ = 0; at_ = 0; return; }
    if (!have || cell_v <= 2.5f) return;
    if (at_ == 0 || now < at_ || now - at_ >= 5000000ULL) avg_ = cell_v;
    else avg_ += (1.0f - std::exp(-float(now - at_) * 1e-6f / 10.0f)) * (cell_v - avg_);
    at_ = now;
}

float CellSag::level(float cell_v) const {
    return avg_ > 0 && cell_v > 2.5f ? std::clamp((avg_ - cell_v) / 0.5f, 0.0f, 1.0f) : 0.0f;
}

int pack_alert(bool warnings, bool fresh, int batt_alert) {
    return warnings && fresh ? std::clamp(batt_alert, 0, 2) : 0;
}

bool pack_blink_dim(int alert, uint64_t now) { return alert == 2 && (now / 200000ULL) % 2ULL == 1ULL; }

const char* pack_warning(int alert, bool state, uint64_t now, uint64_t since) {
    const uint64_t t = now >= since ? now - since : 0;
    if (alert <= 0 || (state && (t / 1200000ULL) % 2ULL == 1ULL)) return nullptr;
    return alert == 2 ? "LAND NOW" : "LOW BATT";
}

int supply_calibrated_mv(int raw_mv, int offset_mv) { return raw_mv > 0 ? std::max(0, raw_mv + offset_mv) : 0; }

int SupplyCells::update(float volts) {
    const int now = canopy::supply_cells(volts);
    if (now <= 0) return cells_;
    if (now <= cells_) { rising_ = agree_ = 0; return cells_; }
    if (now != rising_) { rising_ = now; agree_ = 0; }
    if (++agree_ >= kSettle) { cells_ = now; rising_ = agree_ = 0; }
    return cells_ ? cells_ : now;
}

int supply_auto_cells(float volts) {
    static std::mutex lock;
    static SupplyCells pack;
    std::lock_guard<std::mutex> hold(lock);
    return pack.update(volts);
}

int supply_alert(int millivolts, int cells, bool li_ion) {
    if (millivolts <= 0) return -1;
    const float volts = millivolts / 1000.0f;
    const int n = cells > 0 ? cells : supply_auto_cells(volts);
    return n > 0 ? canopy::cell_alert(volts / n, li_ion) : -1;
}
} // namespace kestrel_ui
