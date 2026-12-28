// The UI's preferences in the settings file: a round trip, the keys as the
// VRX Pro writes them, and the AR9311s' older file moved in once.
#include "ui/preferences.hpp"
#include "ui/settings.hpp"
#include "ui/remote_config.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>
using namespace kestrel_ui;
namespace {
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
void write(const std::string& path, const std::string& text) { std::ofstream(path) << text; }
bool exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }
}  // namespace

int main() {
    try {
        const char* root = std::getenv("TMPDIR");
        std::string pattern = std::string(root ? root : "/tmp") + "/kestrel-ui-prefs-XXXXXX";
        std::vector<char> dir(pattern.begin(), pattern.end()); dir.push_back('\0');
        if (!mkdtemp(dir.data())) throw std::runtime_error("Cannot create a test directory");
        const std::string conf = std::string(dir.data()) + "/receiver.conf";
        const std::string old = std::string(dir.data()) + "/ui.conf";

        {   // Nothing saved: the defaults given, untouched.
            Settings s; s.load(conf);
            check(load_preferences(s) == UiPreferences{}, "An empty settings file gives the defaults");
            UiPreferences c;
            bool clocks = true;
            const int when[] = {0, 1, 1, 2, 2};
            for (int i = 0; i <= 4; ++i) { c.clock = i; clocks &= c.clock_when() == when[i] && (i == 0 || c.clock_24h() == (i % 2 == 0)); }
            check(clocks, "The clock's row as when (never, idle, always) and how (12H, 24H)");
            UiPreferences mine; mine.dynamic = 2; mine.clock = 2;
            check(load_preferences(s, mine) == mine, "A receiver's own defaults hold until the user picks");
        }
        {   // Debug's two settings out of step, as a file from before they were one row holds them.
            const std::string half = std::string(dir.data()) + "/half.conf";
            Settings s; s.load(half);
            s.set(hud::setting::fps_counter, true); s.set(hud::setting::hud_debug, false);
            UiPreferences got = load_preferences(s);
            check(got.debug && got.fps_counter, "The figures on and the logs off start as Debug on: both on");
            s.set(hud::setting::fps_counter, false); s.set(hud::setting::hud_debug, true);
            got = load_preferences(s);
            check(got.debug && got.fps_counter, "The logs on and the figures off start as Debug on too");
            s.set(hud::setting::hud_debug, false);
            got = load_preferences(s);
            check(!got.debug && !got.fps_counter, "Both off stay off");
            const std::string file = std::string(dir.data()) + "/half-ui.conf";
            write(file, "KESTREL_UI_SETTINGS=1\nfps_counter=1\ndebug=0\n");
            got = read_preferences_file(file);
            check(got.debug && got.fps_counter, "The older preferences file reads the same way");
            unlink(file.c_str());
        }
        UiPreferences p;
        p.theme = 2; p.fps = 30; p.repeat = false; p.per_cell = false; p.clock = 3;
        p.bf_osd = true; p.debug = true; p.dynamic = 3; p.ui_scale = 13; p.link_edge_warning = false;
        p.fps_counter = true; p.battery = 1; p.battery_cells = 4; p.voltage_offset_mv = 850; p.hud_warnings = true;
        p.beeps = kBeepKeys | kBeepPairing; p.supply_warning = false; p.rec_on_arm = true; p.startup_beep = false;
        p.canopy_layout.at(0, canopy::Slot::Small2) = canopy::Field::Altitude;
        p.canopy_layout.at(1, canopy::Slot::Big) = canopy::Field::None;
        p.canopy_layout.at(1, canopy::Slot::Row2) = canopy::Field::FlightRow;
        p.hud_height = -6; p.hud_inset = 12; p.stick_menu = true;
        {
            Settings s; s.load(conf); store_preferences(s, p); s.flush();
            Settings back; back.load(conf);
            check(load_preferences(back) == p, "Every preference survives the settings file");
            check(load_preferences(back).hud == 1 && back.get(hud::setting::hud_warnings),
                  "ALERTS > Craft Battery's SCREEN is hud_warnings, beside the canopy");
            check(!back.get(hud::setting::supply_warning), "Receiver Battery's SCREEN off is supply_warning false");
            check(back.get(hud::setting::clock_show) == 2 && back.get(hud::setting::clock_mode) == 1,
                  "ON 12H is clock_show ALWAYS, clock_mode 12H, as the VRX Pro keeps them");
            check(back.get(hud::setting::volt_mode) == 1, "PACK is the VRX Pro's volt_mode 1");
            check(back.get(hud::setting::beeps) == 10, "ALERTS: Key Press and Pairing Tones on, as beeps 10");
            check(back.text(hud::setting::startup_beep) == "false", "Startup Tone OFF is startup_beep false");
            check(back.get(hud::setting::canopy_slot(0, canopy::Slot::Small2)) == "altitude" &&
                  back.get(hud::setting::canopy_slot(1, canopy::Slot::Big)) == "none" &&
                  back.text(hud::setting::canopy_slot(0, canopy::Slot::Big)).empty(),
                  "The canopy's spots: canopy_<side>_<spot>, a field's id, defaults left out");
        }
        {   // The HUD's place: what the file holds, if it is a value the menu has; else none.
            write(conf, "hud_height: 7\nhud_inset: 40\n");
            Settings s; s.load(conf);
            check(load_preferences(s).hud_height == 0 && load_preferences(s).hud_inset == 0,
                  "HUD Height and Inset off the step or out of range read as none");
            write(conf, "hud_height: -20\nhud_inset: 20\n");
            Settings t; t.load(conf);
            check(load_preferences(t).hud_height == -20 && load_preferences(t).hud_inset == 20, "...the ends of the ranges taken");
        }
        {   // A file saved before Startup Tone existed (beeps but no startup_beep): the tone on.
            write(conf, "beeps: 10\n");
            Settings s; s.load(conf);
            const UiPreferences old_file = load_preferences(s);
            check(old_file.beeps == 10 && old_file.startup_beep, "An older beeps leaves the start-up tone on");
        }
        {   // Only what is in the file or not the receiver's default: no keys of the other receiver's rows.
            write(conf, "");
            Settings s; s.load(conf); store_preferences(s, UiPreferences{}); s.flush();
            Settings back; back.load(conf);
            check(back.all_text().empty(), "The defaults write nothing");
            UiPreferences vrx; vrx.hud = 1; vrx.bf_osd = true; vrx.clock = 2; vrx.dynamic = 2;
            UiPreferences mine = vrx; mine.hud = 2;
            store_preferences(back, mine, vrx); back.flush();
            Settings again; again.load(conf);
            check(again.text(hud::setting::hud_overlay) == "2" && again.text(hud::setting::key_repeat).empty() &&
                  again.text(hud::setting::rx_battery).empty() && again.text(hud::setting::ui_fps).empty(),
                  "A change writes its own key, not the other receiver's");
            check(load_preferences(again, vrx) == mine, "...and reads back the same");
            mine.hud = 1; store_preferences(again, mine, vrx); again.flush();
            Settings last; last.load(conf);
            check(last.text(hud::setting::hud_overlay) == "1", "Back to the default is written over the old choice");
        }
        {   // Only older keys in the file: a choice back to the default is written over them.
            write(conf, "hud_style: 0\nhud_detail: 1\nmsp_mode: 0\nshow_clock: false\n");
            Settings s; s.load(conf);
            UiPreferences vrx; vrx.hud = 1; vrx.bf_osd = true; vrx.clock = 2;
            const UiPreferences old = load_preferences(s, vrx);
            check(old.hud == 2 && !old.bf_osd && old.clock == 0, "The older keys read as ARENA, no OSD, no clock");
            store_preferences(s, vrx, vrx); s.flush();
            Settings back; back.load(conf);
            check(load_preferences(back, vrx) == vrx, "Back to the defaults sticks over the older keys");
        }
        {   // A file the VRX Pro wrote, older keys and all.
            write(conf, "hud_overlay: 2\nclock_show: 1\nclock_mode: 2\nvolt_mode: 0\nui_scale: 1.200000\n"
                        "hud_reactivity: true\nbf_osd: -1\nmsp_mode: 0\nhud_theme: 1\n");
            Settings s; s.load(conf);
            const auto v = load_preferences(s);
            check(v.hud == 2 && v.clock == 2 && v.per_cell && v.ui_scale == 12 && v.dynamic == 2 && !v.bf_osd && v.theme == 1,
                  "The VRX Pro's keys read as the same choices");
            store_preferences(s, v); s.flush();
            Settings back; back.load(conf);
            check(back.get(hud::setting::hud_overlay) == 2, "ARENA is kept as ARENA");
            auto canopy = v; canopy.hud = 1; store_preferences(back, canopy);
            check(back.get(hud::setting::hud_overlay) == 1, "CANOPY chosen over ARENA is CANOPY");
            auto off = v; off.hud = 0; store_preferences(back, off);
            check(back.get(hud::setting::hud_overlay) == 0, "The HUD off is OFF");
        }
        {
            write(conf, "hud_detail: 0\nshow_clock: false\n");
            Settings s; s.load(conf);
            const auto v = load_preferences(s);
            check(!v.hud && v.clock == 0, "The oldest keys (hud_detail, show_clock) are read as the VRX Pro reads them");
        }
        {   // The AR9311s' older file moves in once.
            unlink(conf.c_str());
            write(old, "KESTREL_UI_SETTINGS=1\ntheme=2\nhud=2\nclock=4\nper_cell=0\nvoltage_offset_mv=100\n");
            Settings s; s.load(conf);
            check(migrate_preferences_file(old, s, conf), "The older file is moved in");
            check(!exists(old) && exists(old + ".migrated"), "It is set aside once its values are in the settings file");
            Settings back; back.load(conf);
            const auto v = load_preferences(back);
            check(v.theme == 2 && v.hud && v.hud_warnings && v.clock == 4 && !v.per_cell && v.voltage_offset_mv == 100,
                  "Its values read back from the settings file");
            check(!migrate_preferences_file(old, s, conf), "Only once");
            write(old, "UNRELATED=1\n");
            bool refused = false;
            try { migrate_preferences_file(old, s, conf); } catch (const std::exception&) { refused = true; }
            check(refused && exists(old), "A file it cannot read is refused and left where it is");
            unlink(old.c_str()); unlink((old + ".migrated").c_str());
        }
        {   // The canopy's spots: a misplaced or unknown field reads as the spot's default.
            write(conf, "canopy_left_big: cell\ncanopy_left_small: warp_drive\ncanopy_right_bar1: video\n");
            Settings s; s.load(conf);
            const auto l = load_preferences(s).canopy_layout;
            check(l.at(0, canopy::Slot::Big) == canopy::Field::Voltage && l.at(0, canopy::Slot::Small) == canopy::Field::Current &&
                  l.at(1, canopy::Slot::Bar1) == canopy::Field::VideoTrack, "A spot takes only its own kind of field");
            Model m; UiPreferences bad; bad.canopy_layout.at(0, canopy::Slot::Row1) = canopy::Field::Speed;
            bool refused = false; try { m.set_preferences(bad); } catch (const std::exception&) { refused = true; }
            check(refused, "A figure in a row's spot is refused");
            const auto spots = canopy::content(canopy::default_layout(), canopy::Readings{});
            check(spots[0].figures[0].shown && !spots[0].figures[0].known && spots[0].figures[0].value == "--" &&
                  spots[0].tracks[0].label == "CELL" && spots[1].tracks[1].segments == canopy::kSegmentsThin &&
                  !spots[0].figures[2].shown && spots[0].rows[1].icon == canopy::RowIcon::Goggles,
                  "The default layout: the canopy as it always was");
        }
        {   // The fast readings, at most 4 a second (canopy::FigureHold).
            canopy::FigureHold hold; canopy::Readings r;
            r.fc_fresh = r.have_cell_v = r.have_amps = true; r.cell_v = 3.90f; r.amps = 10;
            hold.apply(r, 1000000);
            canopy::Readings b = r; b.cell_v = 3.80f; b.amps = 30; b.timer_s = 7;
            hold.apply(b, 1100000);
            check(b.cell_v == 3.90f && b.amps == 10 && b.timer_s == 7, "Within 250 ms the pack and amps hold; the timer passes");
            canopy::Readings w = b; w.cell_v = 3.50f; w.batt_alert = 1;
            hold.apply(w, 1150000);
            check(w.cell_v == 3.50f, "A warning takes the reading at once");
            canopy::Readings c = w; c.cell_v = 3.40f;
            hold.apply(c, 1400000);
            check(c.cell_v == 3.40f, "After 250 ms the reading moves");
        }
        {   // The configurator's requests (ui/remote_config.hpp).
            using namespace kestrel_ui::remote_config;
            std::vector<std::pair<std::string, std::string>> c; std::string why;
            check(parse("format: 1\ncanopy_left_big: speed\ncanopy_right_row1: none\ncanopy_left_bar2: default\n", c, why) &&
                  c.size() == 3, "A request of spots, none and default");
            check(!parse("canopy_left_big: speed\nhud_theme: 2\n", c, why), "A key the configurator may not set refuses all");
            check(!parse("canopy_left_big: cell\n", c, why), "A track in a figure's spot refused");
            check(!parse("canopy_left_big: speed\ncanopy_left_big: current\n", c, why), "A key given twice refused");
            check(!parse("format: 2\ncanopy_left_big: speed\n", c, why), "A newer format refused");
            check(!parse("", c, why), "An empty request refused");
            check(parse("hud_height: 6\nhud_inset: 10\n", c, why) && c.size() == 2, "The HUD's place: height and inset");
            check(parse("hud_height: -20\nhud_inset: default\n", c, why), "...the lowest height, the inset back to none");
            check(!parse("hud_height: 22\n", c, why) && !parse("hud_inset: 3\n", c, why) && !parse("hud_inset: -2\n", c, why) &&
                      !parse("hud_height: 4x\n", c, why) && !parse("hud_height: \n", c, why),
                  "...out of range, off the step, or not a number refused");
            check(parse("ui_scale: 150\n", c, why) && parse("ui_scale: 50\n", c, why) && parse("ui_scale: 200\n", c, why) &&
                      parse("ui_scale: default\n", c, why), "UI Scaling, in percent: 0.5x .. 2.0x, and back to 1.0x");
            check(!parse("ui_scale: 155\n", c, why) && !parse("ui_scale: 40\n", c, why) && !parse("ui_scale: 210\n", c, why) &&
                      !parse("ui_scale: 1.5\n", c, why), "...off its steps of 10, out of range, or not whole refused");
            const std::string rc = std::string(dir.data()) + "/rc";
            write(conf, "");
            Settings s; s.load(conf);
            Watcher w(s, rc);
            w.publish(load_preferences(s));
            std::ifstream cur(rc + "/current"); std::string all((std::istreambuf_iterator<char>(cur)), {});
            check(all.find("canopy_right_big: speed\n") != std::string::npos && all.find("fields.row: flight,") != std::string::npos,
                  "current: every spot and the fields each kind takes");
            check(all.find("hud_height: 0\n") != std::string::npos && all.find("hud_inset: 0\n") != std::string::npos &&
                      all.find("range.hud_height: -20,20,2\n") != std::string::npos &&
                      all.find("range.hud_inset: 0,20,2\n") != std::string::npos,
                  "current: the HUD's place, and its ranges");
            check(all.find("ui_scale: 100\n") != std::string::npos && all.find("range.ui_scale: 50,200,10\n") != std::string::npos,
                  "current: UI Scaling, in percent, and its range");
            write(rc + "/set", "hud_height: 8\nhud_inset: 4\nui_scale: 150\n");
            check(w.poll(200000), "The HUD's place taken");
            {
                Settings back; back.load(conf);
                const UiPreferences q = load_preferences(back);
                check(q.hud_height == 8 && q.hud_inset == 4 && q.ui_scale == 15, "...and in the file at once, UI Scaling as 1.5x");
                w.publish(q);
                std::ifstream cur2(rc + "/current"); std::string now((std::istreambuf_iterator<char>(cur2)), {});
                check(now.find("hud_height: 8\n") != std::string::npos && now.find("hud_inset: 4\n") != std::string::npos &&
                          now.find("ui_scale: 150\n") != std::string::npos,
                      "...and current says so");
            }
            write(rc + "/set", "hud_height: default\nhud_inset: default\nui_scale: default\n");
            check(w.poll(500000), "All back to the defaults");
            {
                Settings back; back.load(conf);
                check(load_preferences(back) == UiPreferences{}, "...gives the defaults again");
                w.publish(load_preferences(back));
                unlink((rc + "/result").c_str());   // as the updater takes it
            }
            write(rc + "/set", "canopy_right_big: altitude\n");
            check(w.poll(1000000) && !exists(rc + "/set") && !exists(rc + "/result"), "A request taken, answered once published");
            Settings back; back.load(conf);
            check(load_preferences(back).canopy_layout.at(1, canopy::Slot::Big) == canopy::Field::Altitude, "...and in the file at once");
            w.publish(load_preferences(back));
            std::ifstream res(rc + "/result"); std::string answer; std::getline(res, answer);
            check(answer == "ok", "...then answered ok");
            write(rc + "/set", "canopy_right_big: cell\n");
            check(!w.poll(1100000) && !w.poll(2000000), "A bad request changes nothing");
            std::ifstream res2(rc + "/result"); std::getline(res2, answer);
            check(answer.rfind("error: ", 0) == 0, "...and is answered with why");
            for (const char* f : {"/current", "/result"}) unlink((rc + f).c_str());
            rmdir(rc.c_str());
        }
        unlink(conf.c_str()); rmdir(dir.data());
        std::puts("PASS: UI preferences in the settings file");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
