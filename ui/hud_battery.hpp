#pragma once
// The batteries as the HUD shows them, on every receiver: the flight pack's
// CELL and SAG tracks and its low-battery warning (ALERTS > AIR UNIT > Battery), and the
// receiver's own supply. Numbers and words only - each engine draws them
// (the VRX Pro's canopy in hud/hud_canopy.cpp, the AR9311s' through
// Controller::hud_data), and the AR9311s' beeper sounds off the same levels.
#include <cstdint>

namespace kestrel_ui {
// The CELL track: 3.3 V empty, 4.2 V full; 0 with no reading.
float cell_level(float cell_v);

// The SAG track: how far the cell sits under its own 10 s average - the
// drop under load, 0.5 V a full track. The average starts again after the
// link is lost or 5 s without a reading.
class CellSag {
public:
    // Each frame: whether the link is up, and the cell as read now (have:
    // a fresh reading).
    void update(uint64_t now, bool linked, bool have, float cell_v);
    float level(float cell_v) const;
    float average() const { return avg_; }
private:
    float avg_ = 0;
    uint64_t at_ = 0;
};

// The flight pack's warning, as the flight controller judges it (BfTelem::
// batt_alert, 1 low, 2 critical): 0 unless ALERTS > AIR UNIT > Battery shows it and the
// reading is fresh.
int pack_alert(bool warnings, bool fresh, int batt_alert);
// Critical: the headline blinks, dimmed every other 200 ms.
bool pack_blink_dim(int alert, uint64_t now);
// The word the state slot shows: LOW BATT or LAND NOW, taking turns every
// 1.2 s with the state when there is one (`state`: ARMED, the flight
// timer...), the warning's turn first from `since` (when it began, so every
// receiver turns in step). nullptr: the state's turn, or no warning.
const char* pack_warning(int alert, bool state, uint64_t now, uint64_t since = 0);
// When the warning began, kept by its caller: 0 while there is none, or
// while ARMED's hold has the slot (`hold`: the state change is read first).
inline uint64_t pack_warning_since(uint64_t since, int alert, bool hold, uint64_t now) {
    return alert <= 0 || hold ? 0 : since ? since : now;
}
// A warning's CELL track never reads empty: at least this much shows.
constexpr float kWarnedCellLevel = 0.12f;

// The receiver's own supply (HUD > Battery Type, Battery Cells, Voltage
// Offset). Its reading with the offset the user set: 0 with no reading.
int supply_calibrated_mv(int raw_mv, int offset_mv);
// Battery Cells on AUTO: the pack's cells, inferred from the highest voltage
// it has held (canopy::supply_cells), not from the voltage now - a 6S sagging
// under 21.5 V read as a healthy 5S, so the warning never came on 5S and 6S
// and went away again on 4S. A count only rises, and only once
// kSettle readings in a row say so (a spike is not a bigger pack); until
// the first has settled it is the reading's own.
class SupplyCells {
public:
    static constexpr int kSettle = 120;   // a second or two of HUD frames
    int update(float volts);              // the cells to judge this reading by, 0 with none
    int cells() const { return cells_; }
private:
    int cells_ = 0, rising_ = 0, agree_ = 0;
};
// The receiver's one supply, for every reader in the process (the HUD of
// either engine, the beeper).
int supply_auto_cells(float volts);
// 0 fine, 1 low, 2 critical, -1 no reading. Per cell, over the pack the user
// set (`cells` 1-6, `li_ion`), else the cells inferred (supply_auto_cells):
// LiPo 3.5 / 3.3 V a cell, Li-ion 3.3 / 3.1 V.
int supply_alert(int millivolts, int cells, bool li_ion);
} // namespace kestrel_ui
