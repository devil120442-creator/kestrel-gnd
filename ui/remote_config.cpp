#include "ui/remote_config.hpp"
#include "ui/settings.hpp"
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace kestrel_ui::remote_config {
namespace {
std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
// The configurator's keys: each spot of both blades, and the kind it takes.
bool spot_of(const std::string& key, canopy::Slot& slot) {
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i)
            if (key == canopy::setting_key(side, canopy::Slot(i))) { slot = canopy::Slot(i); return true; }
    return false;
}
// The canopy's place on the screen (ui/hud_place.hpp) and its size (DISPLAY >
// UI Scaling, in percent here: 100 is 1.0x): a number in its range, on its steps.
struct Place { const char* key; int min, max, step; };
constexpr Place kPlaces[] = {{"hud_height", hud_place::kHeightMin, hud_place::kHeightMax, hud_place::kStep},
                             {"hud_inset", hud_place::kInsetMin, hud_place::kInsetMax, hud_place::kStep},
                             {"ui_scale", 50, 200, 10}};
const Place* place_of(const std::string& key) {
    for (const Place& p : kPlaces) if (key == p.key) return &p;
    return nullptr;
}
bool place_value(const Place& p, const std::string& value) {
    if (value.empty() || value.size() > 4) return false;
    size_t used = 0;
    int v = 0;
    try { v = std::stoi(value, &used); } catch (...) { return false; }
    return used == value.size() && v >= p.min && v <= p.max && (v - p.min) % p.step == 0;
}
// What the settings file keeps for a value: UI Scaling as its scale ("1.5"),
// the rest as given.
std::string stored(const std::string& key, const std::string& value) {
    if (key != "ui_scale") return value;
    const int v = std::stoi(value);
    return std::to_string(v / 100) + "." + std::to_string(v % 100 / 10);
}
MadeSetting<std::string> setting_of(const std::string& key) {
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i)
            if (key == canopy::setting_key(side, canopy::Slot(i))) return hud::setting::canopy_slot(side, canopy::Slot(i));
    if (key == "ui_scale") return {key, "1.0"};
    if (place_of(key)) return {key, "0"};
    return {key, ""};
}
// A whole file, written safely: a .tmp renamed over it.
bool write_file(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out || !(out << text) || !out.flush()) { unlink(tmp.c_str()); return false; }
    }
    if (rename(tmp.c_str(), path.c_str())) { unlink(tmp.c_str()); return false; }
    return true;
}
}  // namespace

bool parse(const std::string& text, std::vector<std::pair<std::string, std::string>>& out, std::string& error) {
    out.clear();
    if (text.size() > kMaxRequest) { error = "request too long"; return false; }
    std::istringstream in(text);
    std::string line;
    std::set<std::string> seen;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto colon = line.find(':');
        if (colon == std::string::npos) { error = "not a setting: " + line; return false; }
        const std::string key = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
        if (key == "format") {
            if (value != std::to_string(kFormat)) { error = "format " + value + " not known here"; return false; }
            continue;
        }
        canopy::Slot slot;
        const Place* place = place_of(key);
        if (!place && !spot_of(key, slot)) { error = "not a setting the configurator can change: " + key; return false; }
        if (!seen.insert(key).second) { error = "given twice: " + key; return false; }
        bool ok = value == "default";
        if (!ok && place) ok = place_value(*place, value);
        else if (!ok) canopy::field_from_id(value, canopy::slot_kind(slot), &ok);
        if (!ok) { error = key + " does not take " + value; return false; }
        out.emplace_back(key, value);
    }
    if (out.empty()) { error = "nothing to change"; return false; }
    return true;
}

std::string snapshot(const UiPreferences& p) {
    std::string s = "format: " + std::to_string(kFormat) + "\n";
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i) {
            const auto slot = canopy::Slot(i);
            s += canopy::setting_key(side, slot) + ": " + canopy::field_id(p.canopy_layout.at(side, slot)) + "\n";
        }
    // The canopy's place and size, and each one's range: "range.<key>: min,max,step".
    s += std::string("hud_height: ") + std::to_string(p.hud_height) + "\n";
    s += std::string("hud_inset: ") + std::to_string(p.hud_inset) + "\n";
    s += std::string("ui_scale: ") + std::to_string(p.ui_scale * 10) + "\n";
    for (const Place& pl : kPlaces)
        s += std::string("range.") + pl.key + ": " + std::to_string(pl.min) + "," + std::to_string(pl.max) + "," +
             std::to_string(pl.step) + "\n";
    for (const auto& [kind, name] : {std::pair{canopy::Kind::Figure, "figure"}, std::pair{canopy::Kind::Track, "track"},
                                     std::pair{canopy::Kind::Row, "row"}}) {
        s += std::string("fields.") + name + ": ";
        bool first = true;
        for (const auto& f : canopy::fields())
            if (f.kind == kind) { s += (first ? "" : ",") + std::string(f.id); first = false; }
        s += "\n";
    }
    return s;
}

Watcher::Watcher(Settings& settings, std::string dir) : settings_(settings), dir_(std::move(dir)) {
    mkdir(dir_.c_str(), 0755);   // the updater makes it too, whichever starts first
}

void Watcher::answer(const std::string& text) {
    if (!write_file(dir_ + "/result", text + "\n"))
        std::fprintf(stderr, "configurator: cannot answer in %s: %s\n", dir_.c_str(), std::strerror(errno));
}

bool Watcher::poll(uint64_t now_us) {
    if (looked_ && now_us - last_us_ < 250000) return false;
    looked_ = true; last_us_ = now_us;
    const std::string path = dir_ + "/set";
    struct stat st;
    if (stat(path.c_str(), &st)) return false;
    std::string text;
    {
        std::ifstream in(path);
        std::ostringstream all; all << in.rdbuf();
        text = all.str();
    }
    unlink(path.c_str());
    std::vector<std::pair<std::string, std::string>> changes;
    std::string error;
    if (st.st_size > off_t(kMaxRequest) || !parse(text, changes, error)) {
        if (error.empty()) error = "request too long";
        std::fprintf(stderr, "configurator: refused: %s\n", error.c_str());
        answer("error: " + error);
        return false;
    }
    for (const auto& [key, value] : changes) {
        const auto setting = setting_of(key);
        if (value == "default") settings_.remove(setting);
        else settings_.set(setting, stored(key, value));
    }
    settings_.flush();   // the unit may be switched off as soon as the page says done
    std::printf("configurator: %zu setting%s changed\n", changes.size(), changes.size() == 1 ? "" : "s");
    answer_pending_ = true;   // once publish() has the new values out
    return true;
}

void Watcher::publish(const UiPreferences& p) {
    if (!write_file(dir_ + "/current", snapshot(p)))
        std::fprintf(stderr, "configurator: cannot write %s/current: %s\n", dir_.c_str(), std::strerror(errno));
    if (answer_pending_) { answer_pending_ = false; answer("ok"); }
}

}  // namespace kestrel_ui::remote_config
