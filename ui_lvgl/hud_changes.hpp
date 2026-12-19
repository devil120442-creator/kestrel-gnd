#pragma once
// What differs between two HUD frames' data, by name ("L figure V", "R row 1",
// "L REC"...): HUD > Debug's once-a-second "why:" (hud_source.cpp) and the
// flight replay's (tools/test/flight_replay_test.cpp). Each name found is counted once
// in why; "other" when nothing named differs.
#include "ui/hud_data.hpp"
#include <cstdint>
#include <map>
#include <string>

namespace kestrel_ui {
void hud_changes(const HudData& o, const HudData& d, std::map<std::string, uint32_t>& why);
}
