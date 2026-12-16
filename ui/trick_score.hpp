#pragma once
// HUD > Trick Score, the same on every receiver: the tricks' mode, the best
// flight and each trick's record read from the settings at the start, the
// row's change applied and kept, the row and the library's records filled
// in for the menu, and a new best or record saved after a flight. The
// tricks themselves are motion::Tricks (motion/tricks.hpp); each engine
// draws the score its own way.
//
// Header-only: the tricks are linked by the receivers' apps, not by the
// UI's own library (the LVGL tools build it without them).
#include "base/settings.hpp"
#include "motion/trick_moves.hpp"
#include "motion/tricks.hpp"
#include "ui/backend_state.hpp"
#include "ui/receiver_rows.hpp"
#include "ui/settings.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace kestrel_ui::trick_score {

// At the start: the mode (AUTO if the file's is not one), the best flight,
// and each trick's record.
inline void load(Settings& settings) {
    auto& tricks = motion::Tricks::get();
    int mode = settings.get(hud::setting::trick_mode);
    if (mode < 0 || mode > 2) mode = 1;
    tricks.set_mode(static_cast<motion::Tricks::Mode>(mode));
    tricks.set_best(settings.get(hud::setting::trick_best));
    const auto& moves = motion::trick_moves();
    for (size_t i = 0; i < moves.size(); i++)
        tricks.set_move_stat(int(i), {settings.get(hud::setting::trick_landed(moves[i].id)),
                                      settings.get(hud::setting::trick_turns(moves[i].id))});
}

// HUD > Trick Score changed: 0 OFF, 1 AUTO (armed only), 2 ON (armed or
// not). Kept at once; what the menu says about it.
inline std::string apply(Settings& settings, int value) {
    if (value < 0 || value > 2) throw std::runtime_error("Trick Score: no such mode");
    settings.set(hud::setting::trick_mode, value);
    settings.flush();
    motion::Tricks::get().set_mode(static_cast<motion::Tricks::Mode>(value));
    return value == 0 ? "技巧分數關閉" : value == 1 ? "技巧分數：僅解鎖時" : "技巧分數：解鎖與否皆計";
}

// The mode as the tricks run it now.
inline int mode() { return int(motion::Tricks::get().mode()); }

// The menu's HUD > Trick Score and Trick Library rows (ui/receiver_rows.hpp).
inline void controls(BackendState& b) { trick_controls(b, mode(), motion::Tricks::get().best()); }

// The trick library's record of each trick, as the library page shows it:
// times landed, the next goal and the one before, the most turns landed.
inline void library_stats(BackendState& b) {
    const auto& moves = motion::trick_moves();
    auto& stats = b.trick_library_stats;
    stats.resize(moves.size());
    for (size_t i = 0; i < moves.size(); i++) {
        const auto st = motion::Tricks::get().move_stat(int(i));
        auto& s = stats[i];
        s.landed = st.landed;
        s.goal = motion::trick_move_goal(st.landed);
        s.prev = 0;
        for (int g = 0; motion::trick_move_goal(g) < s.goal; g = motion::trick_move_goal(g)) s.prev = motion::trick_move_goal(g);
        if (st.turns > 1) {
            char best[48];
            motion::trick_name(moves[i].kind, st.turns, moves[i].dir, best, sizeof(best));
            s.best = best;
        } else {
            s.best.clear();
        }
    }
}

// After a flight: a new best and the tricks' new records, kept.
inline void save(Settings& settings) {
    auto& tricks = motion::Tricks::get();
    int best = 0;
    if (tricks.take_best_to_save(&best)) {
        settings.set(hud::setting::trick_best, best);
        printf("tricks: %d, the best flight yet, saved\n", best);
    }
    if (const unsigned changed = tricks.take_move_stats_to_save()) {
        const auto& moves = motion::trick_moves();
        for (size_t i = 0; i < moves.size(); i++) {
            if (!(changed & (1u << i))) continue;
            const auto st = tricks.move_stat(int(i));
            settings.set(hud::setting::trick_landed(moves[i].id), st.landed);
            settings.set(hud::setting::trick_turns(moves[i].id), st.turns);
        }
    }
}

}  // namespace kestrel_ui::trick_score
