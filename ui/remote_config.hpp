#pragma once
// Settings from the fpvOS configurator (the Flasher's HUD page), through the
// unit's updater (fpvOS, fpvos-update's receiver.c: GET_CONFIG and
// SET_CONFIG). The updater never writes the settings file itself - this app
// keeps it, and would write its own copy over the top - so the two meet in a
// RAM directory:
//
//   current  this app's: every key the configurator may set, as it is now,
//            and the choices each takes. Written at start and after each change.
//   set      the updater's: "key: value" lines, the change asked for. Taken
//            (and removed) here, checked whole, then applied or refused.
//   result   this app's answer to it: "ok", or "error: <why>".
//
// Only the keys listed here can be set, each to a value it takes: anything
// else refuses the whole request, and nothing of it is applied. They are the
// canopy's spots (canopy_<side>_<spot>: a field's id), its place on the
// screen (hud_height, hud_inset) and its size (ui_scale, DISPLAY > UI Scaling:
// 100 is 1.0x): each a number of percent in the range `current` gives as
// "range.<key>: min,max,step". A configurator that finds no hud_height (or
// ui_scale) in `current` talks to a receiver from before them.
#include "base/settings.hpp"
#include "ui/model.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace kestrel_ui::remote_config {

inline constexpr const char* kDir = "/run/kestrel-config";
// The format of `current` and of a request; a configurator that reads a newer
// one than it knows should say so rather than guess.
inline constexpr int kFormat = 1;
// The longest request taken, bytes: every spot of both blades with room to spare.
inline constexpr size_t kMaxRequest = 4096;

// "key: value" lines, checked: each key one the configurator may set, given
// once, with a value it takes ("default": the receiver's own). False and why
// on the first that is not.
bool parse(const std::string& text, std::vector<std::pair<std::string, std::string>>& out, std::string& error);
// The configurator's view of `p`: the format, each key and its value, the
// HUD place's ranges, then the fields each kind of spot takes
// ("fields.figure: voltage,current,...").
std::string snapshot(const UiPreferences& p);

class Watcher {
public:
    explicit Watcher(Settings& settings, std::string dir = kDir);
    // A request waiting? Takes it, applies it to the settings (written to the
    // file at once) and answers it. True when the settings changed: the caller
    // reloads its preferences, then publishes them. Looks at most every 250 ms.
    bool poll(uint64_t now_us);
    // Writes `current` for the configurator to read; then answers a request
    // poll() applied, so the configurator reading back after "ok" sees it.
    void publish(const UiPreferences& p);
private:
    void answer(const std::string& text);
    Settings& settings_;
    std::string dir_;
    uint64_t last_us_ = 0;
    bool looked_ = false, answer_pending_ = false;
};

}  // namespace kestrel_ui::remote_config
