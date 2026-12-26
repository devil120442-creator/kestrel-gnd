// What a key does in the menu every receiver runs (ui/controller.hpp): rows
// applied on OK (the AR9311s' UI rows), rows applied as they are stepped (the
// VRX Pro's, MenuCaps::live_preferences, and a receiver control marked live),
// and a receiver's control taking the place of a shared row's stand-in.
#include "ui/controller.hpp"
#include "ui/format_card_flow.hpp"
#include "ui/usb_storage_flow.hpp"
#include "ui/receiver_rows.hpp"
#include "ui/menu_rows.hpp"
#include "ui/right_panel_text.hpp"
#include "ui/battery_alarm.hpp"
#include "ui/idle_screen.hpp"
#include "ui/video_reveal.hpp"
#include "ui/frame_rate.hpp"
#include "ui/text_wrap.hpp"
#include "ui/bind_guard.hpp"
#include "ui/record_on_arm.hpp"
#include <cstring>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
using namespace kestrel_ui;
namespace {
// A card for the format flow: what it says, and how often each was asked.
struct FakeCard {
    struct Result { bool ok = false; std::string text; };
    static inline int checks = 0, starts = 0;
    static inline bool ok = true;
    static inline std::string outcome;
    static Result check() { ++checks; return {ok, "32 GB card"}; }
    static inline bool start_ok = true;
    static Result start() { ++starts; return {start_ok, start_ok ? "Formatting" : "No card"}; }
    static std::string take_result() { std::string r = outcome; outcome.clear(); return r; }
    static constexpr unsigned arm_ms = 5000, gap_ms = 800;
};
// The USB Storage helper: its status line, as the worker would write it.
struct FakeUsb {
    struct Result { bool ok = false; std::string text; };
    static inline std::string line;
    static inline bool away = false;
    static inline int ons = 0, offs = 0;
    static Result check() { return {true, "SD card, 63.9 GB"}; }
    static Result on() { ++ons; line = "starting"; return {true, "Sharing the SD card, 63.9 GB"}; }
    static Result off() { ++offs; return {true, "Giving the card back"}; }
    static std::string status() { return line; }
    static void set_away(bool a) { away = a; }
};
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error(why);
    std::printf("ok: %s\n", why.c_str());
}
const MenuRow* find(const std::vector<MenuRow>& rows, const std::string& id) {
    for (const auto& r : rows) if (r.id == id && !r.heading) return &r;
    return nullptr;
}
// The menu open on row `id`, its value being changed.
void edit(Controller& c, const std::string& id) {
    auto& m = c.model();
    c.open_menu();
    c.key(Key::Enter);   // the blade picked: its section
    check(m.focus_row(id, monotonic_us()), "the row " + id + " is listed");   // its section and row
    check(m.rows(monotonic_us())[m.selected].id == id, "on " + id);
    c.key(Key::Enter);
    check(m.stage == MenuStage::Edit, "editing " + id);
}
}
int main() {
    try {
        // The AR9311s: a UI row waits for OK.
        {
            Model m; Controller c(m);
            int saved = 0; UiPreferences last;
            c.save_preferences = [&](const UiPreferences& p) { ++saved; last = p; };
            const int before = m.preferences().clock;
            edit(c, "clock");
            c.key(Key::Down);
            check(saved == 0 && m.pending("clock"), "stepped, not saved: pending");
            c.key(Key::Enter);
            check(saved == 1 && last.clock == (before + 1) % 5 && !m.pending("clock"), "OK saves it");
        }
        // The VRX Pro: every UI row saved as it is stepped.
        {
            Model m; Controller c(m);
            m.menu.live_preferences = true;
            int saved = 0; UiPreferences last;
            c.save_preferences = [&](const UiPreferences& p) { ++saved; last = p; };
            const int before = m.preferences().clock;
            edit(c, "clock");
            c.key(Key::Down);
            check(saved == 1 && last.clock == (before + 1) % 5 && !m.pending("clock"), "stepped: saved, nothing pending");
            c.key(Key::Down);
            check(saved == 2 && last.clock == (before + 2) % 5, "each step saved");
            c.key(Key::Enter);
            check(saved == 2 && m.stage == MenuStage::Browse, "OK only closes it");
        }
        // A receiver's control: in place of the shared row's stand-in, with
        // its own help; live, applied on each step.
        {
            Model m; Controller c(m);
            std::vector<std::pair<std::string, int>> applied;
            c.apply_receiver = [&](const std::string& id, int v) { applied.push_back({id, v}); return std::string(); };
            auto& bg = m.backend.controls["bg_video"];
            bg.known = bg.enabled = bg.live = true; bg.value = 1;
            bg.choices = {{0, "OFF"}, {1, "ON"}};
            bg.help = "Its own words."; bg.warning = "Careful.";
            const auto rows = [&] { m.tab = 3; return m.rows(monotonic_us()); }();
            const MenuRow* row = find(rows, "bg_video");
            check(row && row->editable && row->value == "ON", "the control, not the AR9311's STATIC reading");
            check(row->help == "Its own words." && row->warning == "Careful." && row->live, "its help, warning and live");
            edit(c, "bg_video");
            c.key(Key::Down);
            check(applied.size() == 1 && applied[0].first == "bg_video" && applied[0].second == 0, "applied on the step");
            check(!m.pending("bg_video"), "never pending");
            bg.value = 0;   // the receiver took it
            c.key(Key::Left);
            check(m.stage == MenuStage::Browse && find(m.rows(monotonic_us()), "bg_video")->value == "OFF", "out of it, where it was put");
        }
        // A control that waits for OK, cancelled: back to where it was.
        {
            Model m; Controller c(m);
            int applied = 0;
            c.apply_receiver = [&](const std::string&, int) { ++applied; return std::string(); };
            auto& src = m.backend.controls["dvr_source"];
            src.known = src.enabled = true; src.value = 0;
            src.choices = {{0, "FPV"}, {1, "SCREEN"}};
            src.choice_help = {"The stream.", "The screen."};
            edit(c, "dvr_source");
            check(find(m.rows(monotonic_us()), "dvr_source")->help == "The stream.", "the help of the value it is on");
            c.key(Key::Down);
            check(applied == 0 && m.pending("dvr_source") && m.option_index() == 1, "stepped: pending, not applied");
            check(find(m.rows(monotonic_us()), "dvr_source")->help == "The screen.", "the help follows the value shown");
            c.key(Key::Enter);
            check(applied == 1 && !m.pending("dvr_source"), "OK applies it");
        }
        // Each blade opens on its receiver's first section.
        {
            Model m; Controller c(m);
            m.menu.first_tab[1] = 1;
            m.backend.vrx.connected = true;
            c.open_menu(); c.key(Key::Right); c.key(Key::Enter);
            check(m.tab == 1, "the air blade on RADIO");
        }
        // DVR > Format: checked when the tab is looked at, armed by a first
        // OK, started by a second (not a double press), taken back by leaving.
        {
            FormatCardFlow<FakeCard> f;
            std::string card;   // what on_card was told, in order
            f.on_card = [&](bool back) { card += back ? "back " : (FakeCard::starts ? "late " : "away "); };
            BackendState b;
            const uint64_t t = 10000000;
            check(FakeCard::checks == 0, "nothing run at the start");
            f.update(true, false, t);
            check(FakeCard::checks == 1, "checked when the tab is looked at");
            bool refused = false;
            try { f.enter(t, "STOP RECORDING FIRST"); } catch (const std::runtime_error&) { refused = true; }
            check(refused && !f.armed(t), "not while recording");
            f.enter(t, "");
            f.control(b, t + 1000);
            check(f.armed(t + 1000) && b.controls["format_card"].hint == "ENTER: ERASE ALL", "a first OK arms it");
            f.enter(t + 100000, "");
            check(FakeCard::starts == 0, "a double press is not a second answer");
            f.update(true, false, t + 200000);
            check(!f.armed(t + 200000), "leaving the row takes it back");
            f.enter(t + 300000, "");
            f.enter(t + 1300000, "");
            check(FakeCard::starts == 1 && f.formatting(), "the second OK starts it");
            check(card == "away ", "the receiver's own files on the card let go of before it starts");
            FakeCard::outcome = "Formatted";
            check(f.update(true, true, t + 2000000) && !f.formatting() && f.result() == "Formatted", "how it went, read");
            check(card == "away back ", "and taken up again once it has ended");
            FakeCard::start_ok = false;
            FakeCard::starts = 0;
            f.enter(t + 3000000, "");
            bool failed = false;
            try { f.enter(t + 4000000, ""); } catch (const std::runtime_error&) { failed = true; }
            check(failed && !f.formatting() && card == "away back away back ", "a format that did not start: taken up again");
            FakeCard::start_ok = true;
        }
        // DVR > USB Storage: the card let go of before the helper is asked,
        // the panel while it is away, back on ENTER or by itself (ejected).
        {
            FakeUsb::line = "off turned off";
            UsbStorageFlow<FakeUsb> u;
            check(!u.active() && u.said().empty() && !FakeUsb::away, "an old line is not news at the start");
            std::vector<bool> card;
            u.on_card = [&](bool back) { card.push_back(back); };
            bool refused = false;
            try { u.enter("Stop recording first"); } catch (const std::runtime_error&) { refused = true; }
            check(refused && FakeUsb::ons == 0 && card.empty(), "not while recording");
            const uint64_t t = 10000000;
            u.enter("");
            check(FakeUsb::ons == 1 && card == std::vector<bool>{false} && FakeUsb::away && u.active(),
                  "files closed, then shared; recorders refuse");
            check(u.prompt().subject == "Sharing the card" && u.prompt().keys.empty(), "the panel while it starts");
            FakeUsb::line = "on SD card, 63.9 GB";
            check(u.update(false, t) == UsbStorageFlow<FakeUsb>::Event::None && u.phase() == UsbStorageFlow<FakeUsb>::Phase::On,
                  "on, read");
            check(u.prompt().subject == "SD card, 63.9 GB" && u.prompt().keys.size() == 1, "the panel while it is on");
            BackendState b;
            u.control(b);
            check(b.controls["usb_storage"].text == "ON" && b.controls["usb_storage"].hint == "ENTER: TURN OFF", "the row");
            check(u.key(false) && FakeUsb::offs == 0, "the panel takes every key, BACK does nothing");
            check(u.key(true) && FakeUsb::offs == 1 && u.phase() == UsbStorageFlow<FakeUsb>::Phase::Stopping, "ENTER gives it back");
            FakeUsb::line = "off turned off";
            check(u.update(false, t + 1000000) == UsbStorageFlow<FakeUsb>::Event::Back && !u.active() && !FakeUsb::away &&
                  card.back() && u.said().empty(), "back for recording, nothing to say");
            // Ejected on the computer: the helper ends it by itself.
            u.enter("");
            FakeUsb::line = "on SD card, 63.9 GB";
            u.update(false, t + 2000000);
            FakeUsb::line = "off ejected on the computer";
            check(u.update(false, t + 2100000) == UsbStorageFlow<FakeUsb>::Event::None, "read twice a second, no more");
            check(u.update(false, t + 2600000) == UsbStorageFlow<FakeUsb>::Event::Back &&
                  u.said() == "USB Storage off: ejected on the computer.", "ejected");
            // A failure (the card busy): said on the panel until a key.
            u.enter("");
            FakeUsb::line = "failed the card is in use";
            check(u.update(false, t + 3200000) == UsbStorageFlow<FakeUsb>::Event::Back && !u.active() && u.showing() &&
                  u.prompt().subject == "Not shared", "a failure said on the panel");
            check(u.key(false, false) && u.showing(), "the failure panel stays for other keys");
            check(u.key(false, true) && !u.showing() && u.prompt().empty(), "BACK puts it away");
            // Restarted while shared: it knows.
            FakeUsb::line = "on SD card, 63.9 GB";
            UsbStorageFlow<FakeUsb> again;
            check(again.active() && FakeUsb::away && !again.prompt().empty(), "a restart while shared");
            FakeUsb::line = "off turned off"; FakeUsb::away = false;
        }
        // The rows every receiver makes the same way.
        {
            BackendState b;
            trick_controls(b, 2, 1234);
            check(b.controls["trick_mode"].text == "ON" && b.controls["trick_mode"].live &&
                  b.controls["trick_mode"].help.find("Best flight: 1234.") != std::string::npos, "Trick Score");
            dvr_source_control(b, true, true);
            check(b.controls["dvr_source"].text == "SCREEN" && b.controls["dvr_source"].choice_help.size() == 2, "Source");
            dvr_storage_controls(b, "/mnt/dvr", int64_t(3) << 30);
            check(b.controls["space"].text == "3.0 GB" && storage_text(-1) == "--" && storage_text(512 << 20) == "512 MB",
                  "Space Left");
        }
        {
            // The pairing window is not opened while the quad is armed
            // (ui/bind_guard.hpp): the flight controller's last word, kept
            // half a minute past it; an open window can always be closed.
            BfTelem f;
            check(!bind_refused(f, 5000000, false), "No flight controller heard: binding is allowed");
            f.arm = 0; f.stamp_us = 4000000;
            check(!bind_refused(f, 5000000, false), "Disarmed: binding is allowed");
            f.arm = 1;
            check(bind_refused(f, 5000000, false), "Armed: no pairing window is opened");
            check(!bind_refused(f, 5000000, true), "Armed: an open pairing window can be closed");
            check(bind_refused(f, 4000000 + kBindArmedHoldUs - 1, false), "A link lost in flight: still refused");
            check(!bind_refused(f, 4000000 + kBindArmedHoldUs, false), "A quad gone quiet for good: binding is allowed again");
        }
        // DVR > Record on Arm, as both receivers drive it.
        {
            using A = RecordOnArm::Action;
            RecordOnArm r;
            check(r.update(0, 1, false, false, "") == A::None, "Off: arming records nothing");
            check(r.update(100, 0, true, false, "") == A::None, "On: disarmed, nothing");
            check(r.update(200, 1, true, false, "") == A::Start, "On: the arming starts REC");
            check(r.update(300, 1, true, true, "a.mp4") == A::None && r.file() == "a.mp4", "Its file is ours");
            check(r.update(400, -1, true, true, "a.mp4") == A::None && r.update(5000, -1, true, true, "a.mp4") == A::None,
                  "The link quiet stops nothing");
            check(r.update(5100, 1, true, true, "a.mp4") == A::None, "Armed again after the quiet: no second start");
            check(r.update(6000, 0, true, true, "a.mp4") == A::None && r.update(8000, 1, true, true, "a.mp4") == A::None &&
                  r.update(9000, 0, true, true, "a.mp4") == A::None && r.update(11999, 0, true, true, "a.mp4") == A::None,
                  "Re-armed within 3 s keeps recording; 3 s from the last disarm not yet up");
            check(r.update(12000, 0, true, true, "a.mp4") == A::Stop && r.file().empty(), "3 s after the disarm it stops");
            RecordOnArm g;   // the goggles started with the craft already armed
            check(g.update(0, 1, true, false, "") == A::Start, "The first word, armed, starts REC");
            RecordOnArm mine;   // a recording the pilot started
            check(mine.update(0, 1, true, true, "p.mp4") == A::None && mine.update(100, 0, true, true, "p.mp4") == A::None &&
                  mine.update(5000, 0, true, true, "p.mp4") == A::None, "One the pilot started is theirs");
            RecordOnArm stopped;   // REC pressed while it records
            stopped.update(0, 1, true, false, ""); stopped.update(100, 1, true, true, "b.mp4");
            check(stopped.update(200, 1, true, false, "") == A::None && stopped.file().empty() &&
                  stopped.update(300, 1, true, true, "c.mp4") == A::None && stopped.update(400, 0, true, true, "c.mp4") == A::None &&
                  stopped.update(5000, 0, true, true, "c.mp4") == A::None, "Stopped with REC, the next one is the pilot's");
            RecordOnArm split;   // the stream's sets changed: the recording goes on in a new file
            split.update(0, 1, true, false, ""); split.update(100, 1, true, true, "s1.mp4");
            check(split.update(200, 1, true, true, "s2.mp4") == A::None && split.file() == "s2.mp4" &&
                  split.update(300, 0, true, true, "s2.mp4") == A::None && split.update(3300, 0, true, true, "s2.mp4") == A::Stop,
                  "A split recording is still ours: its new file stops 3 s after the disarm");
            RecordOnArm split_after;   // split after the disarm, in the 3 s
            split_after.update(0, 1, true, false, ""); split_after.update(100, 1, true, true, "t1.mp4"); split_after.update(200, 0, true, true, "t1.mp4");
            check(split_after.update(1000, 0, true, true, "t2.mp4") == A::None && split_after.update(3200, 0, true, true, "t2.mp4") == A::Stop,
                  "Split in the 3 s after the disarm: the new file stops");
            RecordOnArm failed;   // the recorder would not start
            failed.update(0, 1, true, false, "");
            check(failed.update(1999, 1, true, false, "") == A::None && failed.update(2000, 1, true, false, "") == A::Start && failed.starts() == 2 &&
                  failed.update(4000, 1, true, false, "") == A::Start && failed.update(6000, 1, true, false, "") == A::Start &&
                  failed.starts() == RecordOnArm::kStarts && failed.update(7000, 1, true, false, "") == A::None,
                  "A start that opened no file in 2 s is asked again while armed");
            check(failed.update(8000, 1, true, false, "") == A::None && failed.update(10000, 1, true, false, "") == A::None &&
                  failed.update(10100, 1, true, true, "d.mp4") == A::None && failed.update(10200, 0, true, true, "d.mp4") == A::None &&
                  failed.update(15000, 0, true, true, "d.mp4") == A::None,
                  "Given up after its last repeat: it claims no later recording");
            RecordOnArm late;   // refused at the arming, taken at the repeat
            late.update(0, 1, true, false, "");
            check(late.update(2000, 1, true, false, "") == A::Start && late.update(2100, 1, true, true, "e.mp4") == A::None &&
                  late.file() == "e.mp4" && late.update(3000, 0, true, true, "e.mp4") == A::None &&
                  late.update(6000, 0, true, true, "e.mp4") == A::Stop,
                  "A repeat that starts is the arming's recording: it stops 3 s after the disarm");
            RecordOnArm landed;   // disarmed before the repeat was due
            landed.update(0, 1, true, false, "");
            check(landed.update(1000, 0, true, false, "") == A::None && landed.update(2000, 0, true, false, "") == A::None &&
                  landed.update(2100, 0, true, true, "f.mp4") == A::None && landed.update(9000, 0, true, true, "f.mp4") == A::None,
                  "Disarmed first: no repeat, and no later recording is its");
        }
        // HUD > Trick Library's page, as both receivers take its keys.
        {
            Model m; Controller c(m);
            m.backend.trick_library = std::make_shared<const std::vector<TrickLibraryMove>>(3);
            c.open_menu();
            m.library_open = true; m.library_selected = 0;
            c.key(Key::Up);
            check(m.library_open && m.library_selected == 2, "Up from the first trick: the last");
            c.key(Key::Down);
            check(m.library_selected == 0, "Down from the last: the first");
            m.library_since_us = 0;
            c.key(Key::Enter);
            check(m.library_since_us > 0, "OK flies it again");
            c.key(Key::Menu);
            check(!m.library_open && m.menu_open, "M closes the page, not the menu");
            m.library_open = true;
            c.key(Key::Left);
            check(!m.library_open, "Left closes it too");
        }
        // A list wrapped where ", " allows (ui/text_wrap.hpp): one character, one unit.
        {
            auto chars = [](const std::string& t) { return float(t.size()); };
            const auto l = wrap_list("Radio Clock, Auto Hop, IMU, Anti-Flicker", 24, chars);
            check(l == std::vector<std::string>{"Radio Clock, Auto Hop,", "IMU, Anti-Flicker"}, "Wrap: at the commas, each kept");
            check(wrap_list("A, B", 100, chars) == std::vector<std::string>{"A, B"}, "Wrap: a short list on one line");
            check(wrap_list("Longer than the room", 5, chars) == std::vector<std::string>{"Longer than the room"},
                  "Wrap: an item longer than the room on its own line");
        }
        // The FPS counter, as both engines count it (ui/frame_rate.hpp).
        {
            FrameRate r;
            check(!r.frame(1000000, 0) && r.text().empty(), "FPS: the first frame only starts the count");
            bool out = false;
            for (int i = 1; i <= 60; ++i) out = r.frame(1000000 + i * 16667, i == 30 ? 4200 : 1000);
            check(out && r.text() == "60 FPS  MAX 4.2 MS", "FPS: frames a second and the slowest one's work");
            check(!r.frame(2100000, 1000) && r.text() == "60 FPS  MAX 4.2 MS", "FPS: the reading held until the next second");
            r.reset();
            check(r.text().empty() && !r.frame(5000000, 0) && !r.frame(5500000, 0) && r.frame(6000000, 2000) &&
                  r.text() == "2 FPS  MAX 2.0 MS", "FPS: switched off and on, counted afresh");
        }
        // The right panel's rows, as both engines show them (ui/right_panel_text.hpp).
        {
            const std::string dot = " \xE2\x80\xA2 ";
            check(vtx_power_text(0, 20, false).empty() && vtx_power_text(200, 0, false) == "200mW" &&
                  vtx_power_text(501, 0, false) == "500mW (A)" && vtx_power_text(501, 22, false) == "200mW (A)" &&
                  vtx_power_text(200, 0, true) == "25mW" &&
                  vtx_power_text(4001, 35, false) == "4W (A)" && vtx_power_text(4001, 13, false) == "25mW (A)" &&
                  vtx_power_text(2000, 0, false) == "2.5W" && vtx_power_text(1000, 29, false) == "1W", "VTX power: live, else set; standby's level; (A) for AUTO");
            VtxLine l = vtx_line(5800, 4, "200mW", true, 47.6f);
            check(l.head == "VTX 5800@20MHz" + dot + "200mW" + dot && l.temp == "48C", "VTX: channel@width, power, temperature");
            l = vtx_line(5800, -1, "", false, 0);
            check(l.head == "VTX 5800MHz" && l.temp.empty(), "VTX: the channel alone");
            l = vtx_line(0, -1, "", true, 50);
            check(l.head == "VTX " && l.temp == "50C", "VTX: the temperature alone");
            check(vtx_line(0, -1, "", false, 0).head.empty(), "VTX: nothing known, nothing said");
            check(rate_line(11.24f, 44.9f, 23.4f, nullptr, 0, 1080, 59) == "11.2/44.9Mbps" + dot + "23ms" + dot + "1080p60",
                  "rate: video/link, latency, mode at the snapped rate");
            const float slices[] = {23, 27};
            check(rate_line(8, 0, 25, slices, 2, 720, 0) == "8.0Mbps" + dot + "23|27ms" + dot + "720p", "rate: each slice's latency");
            check(rate_line(26, 44.9f, 23, nullptr, 0, 1044, 120) == "26.0/44.9Mbps" + dot + "23ms" + dot + "1080p120",
                  "rate: 1044 lines is 1080p120, as the menu names it");
            for (int fps : {49, 50, 51, 52})
                check(rate_line(26, 0, 23, nullptr, 0, 1080, fps) == "26.0Mbps" + dot + "23ms" + dot + "1080p50",
                      "rate: a 50 fps camera is 1080p50, measured 49 too");
            check(rate_line(26, 0, 23, nullptr, 0, 1080, 48) == "26.0Mbps" + dot + "23ms" + dot + "1080p48", "rate: 48 is 48");
            // The camera's mode, whatever the screen shows of it.
            auto mode = [&](int lines, int fps, int h, int measured, bool arriving) {
                const auto m = shown_mode(lines, fps, h, measured, arriving);
                return rate_line(0, 0, -1, nullptr, 0, m.height, m.fps).substr(std::strlen("--") * 2 + dot.size() * 2);
            };
            check(mode(864, 120, 864, 60, true) == "864p120", "rate: 864p120 on a 60 Hz screen");
            check(mode(1056, 60, 1040, 60, true) == "1056p60", "rate: a 4:3 picture's own height");
            check(mode(1044, 120, 1044, 60, true) == "1080p120", "rate: 1080p120 on a 60 Hz screen");
            check(mode(0, 0, 720, 59, true) == "720p60", "rate: measured where the stream does not say");
            check(mode(864, 120, 864, 60, false) == "864p", "rate: none while no pictures arrive");
            check(mode(864, 120, 0, 0, false) == "--", "rate: no picture yet");
            check(rate_line(0, 0, -1, nullptr, 0, 0, 0) == "--" + dot + "--" + dot + "--", "rate: nothing known");
        }
        // The idle screen and the bind words, as every receiver says them (ui/idle_screen.hpp).
        {
            const uint64_t t = 20000000;
            // The idle screen giving way to the picture (ui/video_reveal.hpp).
            VideoReveal r;
            using RS = VideoReveal::State;
            check(r.state() == RS::Background && r.progress(t) == 0, "starts on the idle screen");
            check(r.picture(t, false, 9, 0) == VideoReveal::Edge::None && r.state() == RS::Background, "no clean picture yet: no wait");
            check(r.picture(t + 20000, true, 1, 0) == VideoReveal::Edge::Waiting, "the first clean picture starts the wait");
            check(r.picture(t + 40000, false, 4.9f, 0) == VideoReveal::Edge::None, "below 5 Mbit/s: still waiting");
            check(r.picture(t + 60000, false, 5.1f, 0) == VideoReveal::Edge::Started && r.state() == RS::Transition,
                  "above 5 Mbit/s: the zoom starts");
            r.tick(t + 60000 + 225000, true);
            check(std::abs(r.progress(t + 60000 + 225000) - 0.5f) < 1e-3f, "half way at 225 ms");
            check(VideoReveal::zoom(0) == 1 && VideoReveal::zoom(1) == 9 && VideoReveal::alpha(0) == 1 && VideoReveal::alpha(1) == 0,
                  "zoom 1 to 9, opacity 1 to 0");
            r.tick(t + 60000 + 450000, true);
            check(r.state() == RS::Live && r.progress(t + 600000) == 1, "live after 450 ms");
            check(!r.tick(t + 60000 + 1400000, true) && r.state() == RS::Live, "a picture 1.4 s late: still live");
            check(r.tick(t + 60000 + 1500000, true) && r.state() == RS::Background, "1.5 s without one: the idle screen again");
            check(r.picture(t + 3000000, true, 0.5f, 0) == VideoReveal::Edge::Started, "back from it: the first clean picture zooms in");
            VideoReveal last;
            last.picture(t, true, 9, 0);
            last.tick(t + 500000, false);
            check(!last.tick(t + 9000000, false) && last.state() == RS::Live, "LAST PICTURE: no idle screen on a stall");
            VideoReveal slow;
            slow.picture(t, true, 1, 0);
            bool started = false;
            for (uint64_t at = t + 20000; at < t + 5000000; at += 20000) started |= slow.picture(at, false, 1, 0) == VideoReveal::Edge::Started;
            check(!started, "a slow link waits");
            check(slow.picture(t + 5000000, false, 1, 0) == VideoReveal::Edge::Started && slow.timed_out(), "up to 5 s");
            VideoReveal capped;
            capped.picture(t, true, 1, 0);
            check(VideoReveal::reveal_mbps(4000) == 2.0f && capped.picture(t + 20000, false, 2.1f, 4000) == VideoReveal::Edge::Started,
                  "a 4 Mbit/s cap: 2 below it is enough");
            VideoReveal gap;
            gap.picture(t, true, 1, 0);
            gap.picture(t + 4000000, false, 1, 0);
            check(gap.picture(t + 6000000, false, 1, 0) == VideoReveal::Edge::None, "pictures stopping start the wait over");
            check(gap.picture(t + 6020000, true, 1, 0) == VideoReveal::Edge::Waiting, "from the next clean one");
            check(lock_stage(false, 0, false, false) == "SEARCHING" && lock_stage(true, 5800, false, false) == "LINK 5800 MHz" &&
                  lock_stage(true, 0, false, false) == "LINK UP" && lock_stage(true, 5800, true, false) == "HANDSHAKE" &&
                  lock_stage(true, 5800, true, true) == "WAITING FOR KEYFRAME", "the lock screen's stages");
            check(bind_text(gnd::BIND_IDLE, 0, 0).head.empty(), "no pairing window, no words");
            check(bind_text(gnd::BIND_RUNNING, 87, 0).head == "BINDING   87s" &&
                  bind_text(gnd::BIND_RUNNING, 87, 0).sub.find("bind again to cancel") != std::string::npos, "binding, and how to cancel");
            check(bind_text(gnd::BIND_OK, 0, 0x0A1B2C3Du).sub == "0A:1B:2C:3D   saved", "bound: the peer, saved");
            check(bind_text(gnd::BIND_LINKED, 0, 0).head == "ALREADY LINKED" && bind_text(gnd::BIND_FAILED, 0, 0).head == "NO AIR UNIT FOUND",
                  "the pairing window's other results");
            std::tm tm{}; tm.tm_hour = 9; tm.tm_min = 5;
            check(clock_text(tm, true) == "09:05" && clock_text(tm, false) == "9:05 AM", "24H padded, 12H not");
            tm.tm_hour = 0; check(clock_text(tm, false) == "12:05 AM", "midnight is 12");
            tm.tm_hour = 12; check(clock_text(tm, false) == "12:05 PM", "noon is 12");
            check(std::string(idle_ready().lead) + " " + idle_ready().word == "HD Ready", "HD Ready");
        }
        // The low-battery alarm, as every receiver sounds it (ui/battery_alarm.hpp).
        {
            BatteryAlarms alarms;
            BfTelem fc;
            uint64_t t = 50000000;
            check(alarms.update(t, 16800, 4, false, fc) == 0, "a full 4S supply, no FC: quiet");
            int heard = 0;
            for (int i = 0; i <= 35; ++i) heard = std::max(heard, alarms.update(t + i * 100000ULL, 13600, 4, false, fc));
            check(heard == 1, "a low 4S supply held 3 s: the low tone");
            check(alarms.update(t + 4000000, 13600, 4, true, fc) == 0, "Li-ion's 3.4 V a cell is no alarm");
            BatteryAlarms quad;
            fc.have_cell_v = true; fc.cell_v = 3.2f; fc.batt_alert = 2;
            heard = 0;
            for (int i = 0; i <= 35; ++i) {
                fc.stamp_us = t + i * 100000ULL;
                heard = std::max(heard, quad.update(t + i * 100000ULL, 0, 0, false, fc));
            }
            check(heard == 2, "the FC's critical batt_alert held 3 s: the critical tone");
            // ALERTS: each battery's sound on its own.
            BatteryAlarms craft_off, rx_off;
            int craft_heard = 0, rx_heard = 0;
            for (int i = 0; i <= 35; ++i) {
                fc.stamp_us = t + i * 100000ULL;
                craft_heard = std::max(craft_heard, craft_off.update(t + i * 100000ULL, 16800, 4, false, fc, kBeepReceiverBattery));
                rx_heard = std::max(rx_heard, rx_off.update(t + i * 100000ULL, 13600, 4, false, BfTelem{}, kBeepCraftBattery));
            }
            check(craft_heard == 0 && rx_heard == 0, "Craft Battery's sound off: no FC alarm; Receiver Battery's off: no supply alarm");
            fc.stamp_us = t;
            check(quad.update(t + 10000000, 0, 0, false, fc) == 0, "stale FC telemetry: no alarm");
        }
        // The batteries, as both engines show them (ui/hud_battery.hpp).
        {
            check(cell_level(4.2f) > 0.999f && cell_level(3.3f) < 0.001f && cell_level(2.0f) == 0.0f, "CELL: 3.3 to 4.2 V");
            CellSag sag;
            const uint64_t t = 100000000;
            sag.update(t, true, true, 4.0f);
            check(sag.average() == 4.0f && std::fabs(sag.level(3.75f) - 0.5f) < 1e-4f, "SAG: the first reading is the average; 0.25 V under is half");
            sag.update(t + 1000000, true, true, 3.0f);
            check(sag.average() > 3.85f && sag.average() < 3.95f, "SAG: a 10 s average, not a peak");
            sag.update(t + 1000000 + 6000000, true, true, 3.5f);
            check(sag.average() == 3.5f, "SAG: starts again after 5 s without a reading");
            sag.update(t + 8000000, false, true, 3.5f);
            check(sag.average() == 0 && sag.level(3.0f) == 0, "SAG: none once the link is lost");
            check(pack_alert(false, true, 2) == 0 && pack_alert(true, false, 2) == 0 && pack_alert(true, true, 5) == 2,
                  "the pack warning: Craft Battery SCREEN and a fresh reading only");
            check(pack_blink_dim(2, 200000) && !pack_blink_dim(2, 0) && !pack_blink_dim(1, 200000), "critical blinks");
            check(std::string(pack_warning(1, false, 0)) == "LOW BATT" && std::string(pack_warning(2, true, 0)) == "LAND NOW" &&
                  !pack_warning(2, true, 1200000) && std::string(pack_warning(2, true, 5000000, 4000000)) == "LAND NOW" &&
                  !pack_warning(0, false, 0),
                  "LOW BATT / LAND NOW, turn about with the state, the warning first from its start");
            check(pack_warning_since(0, 1, false, 7) == 7 && pack_warning_since(7, 1, false, 9) == 7 &&
                  pack_warning_since(7, 1, true, 9) == 0 && pack_warning_since(7, 0, false, 9) == 0,
                  "the warning's start: kept, and none through ARMED's hold");
            {
                using canopy::vtx_heat_warning;
                const auto said = [](const char* s) { return std::string(s ? s : ""); };
                check(!vtx_heat_warning(true, 89.9f, false, true, 0) && !vtx_heat_warning(false, 95.0f, false, true, 0) &&
                      said(vtx_heat_warning(true, 90.0f, false, true, 0)) == "VTX HOT" &&
                      said(vtx_heat_warning(true, 90.0f, false, true, 1200000)) == "CAM OFF SOON" &&
                      said(vtx_heat_warning(true, 88.0f, true, true, 0)) == "VTX HOT" &&
                      said(vtx_heat_warning(false, 0.0f, true, true, 1200000)) == "CAM OFF",
                      "VTX heat: a warning from 90 C, then why the camera is off");
                check(said(vtx_heat_warning(true, 92.0f, false, false, 0)) == "VTX HOT" &&
                      said(vtx_heat_warning(true, 92.0f, false, false, 1200000)) == "VTX HOT" &&
                      !vtx_heat_warning(true, 89.0f, false, false, 1200000),
                      "VTX heat: stock or armed, VTX HOT alone - no CAM OFF SOON it will not do");
                check(canopy::vtx_heat_since(0, true, 4500000) == 4500000 && canopy::vtx_heat_since(4500000, true, 9000000) == 4500000 &&
                      !canopy::vtx_heat_since(4500000, false, 9000000) && !canopy::vtx_heat_on(false, true, 99.0f, true) &&
                      said(vtx_heat_warning(true, 92.0f, false, true, 5000000, 4500000)) == "VTX HOT" &&
                      said(vtx_heat_warning(true, 92.0f, false, true, 5800000, 4500000)) == "CAM OFF SOON",
                      "VTX heat: turns from its start, VTX HOT first; nothing unlinked");
            }
            check(supply_alert(0, 0, false) == -1 && supply_alert(16800, 0, false) == 0 && supply_alert(13600, 4, false) == 1 &&
                  supply_alert(13600, 4, true) == 0 && supply_alert(9600, 0, false) == 2, "the receiver's supply");
            {
                // Battery Cells on AUTO: the pack's cells are those of its
                // highest voltage, so a 6S falling through 21.5 V is no 5S.
                SupplyCells pack;
                check(pack.update(0.0f) == 0 && pack.update(25.2f) == 6 && pack.update(11.1f) == 3, "no pack settled: each reading's own cells");
                for (int i = 0; i < SupplyCells::kSettle; i++) pack.update(25.0f);
                check(pack.cells() == 6 && pack.update(21.0f) == 6 && canopy::cell_alert(21.0f / pack.update(21.0f)) == 1 &&
                      canopy::cell_alert(19.8f / pack.update(19.8f)) == 2 && pack.update(0.0f) == 6,
                      "a 6S stays a 6S as it sags: low at 3.5 V a cell, critical at 3.3");
                SupplyCells four;
                for (int i = 0; i < SupplyCells::kSettle; i++) four.update(16.6f);
                for (int i = 0; i < SupplyCells::kSettle - 1; i++) four.update(17.8f);
                check(four.update(16.6f) == 4 && four.cells() == 4, "a spike short of the settling time is not a bigger pack");
                for (int i = 0; i < SupplyCells::kSettle; i++) four.update(20.5f);
                check(four.cells() == 5 && four.update(13.4f) == 5, "a higher voltage that holds is: the count only rises");
            }
            check(supply_calibrated_mv(0, 500) == 0 && supply_calibrated_mv(12000, -250) == 11750 &&
                  supply_calibrated_mv(200, -1000) == 0, "Voltage Offset: on a reading, never below 0");
            check(supply_alert(supply_calibrated_mv(14000, 0), 4, false) == 1 &&
                  supply_alert(supply_calibrated_mv(14000, 500), 4, false) == 0 &&
                  supply_alert(supply_calibrated_mv(14000, 0), 4, true) == 0 &&
                  supply_alert(supply_calibrated_mv(12400, 0), 4, true) == 2,
                  "the supply judged by offset, cells and type together");
            Model m; Controller c(m);
            const uint64_t now = monotonic_us();
            m.hud_warnings = true;
            m.backend.vrx.stamp_us = now; m.backend.vrx.connected = true; m.backend.vrx.mcs = 3;
            auto& f = m.backend.flight;
            f.stamp_us = now; f.have_cell_v = true; f.cell_v = 3.4f; f.arm = 0; f.batt_alert = 2;
            c.tick(now);
            auto left = c.hud_data(now).panels[0];
            check(left.content.figures[0].alert == 2 && left.content.tracks[0].alert == 2 && left.content.tracks[0].level >= kWarnedCellLevel,
                  "the canopy's headline and CELL in the crit colour");
            check(left.state == "LAND NOW", "LAND NOW first, then turns with DISARMED");
            m.hud_warnings = false;
            left = c.hud_data(now).panels[0];
            check(left.content.figures[0].alert == 0 && left.state == "DISARMED", "Craft Battery's SCREEN off: no warning");
            m.backend.vrx.local_stamp_us = now; m.backend.vrx.voltage_mv = 13600; m.battery_cells = 4;
            check(c.hud_data(now).panels[0].content.rows[1].parts.back().alert == 1, "a low supply in amber");
            m.supply_warning = false;
            check(c.hud_data(now).panels[0].content.rows[1].parts.back().alert == 0, "Receiver Battery's SCREEN off: the supply uncoloured");
        }
        {
            // The gallery's strip (ui/gallery_strip), as the VRX Pro's: the
            // recordings oldest to newest, the live tile, STATS.
            // Each key goes straight to its view: no motion on these receivers.
            Model m; Controller c(m);
            std::vector<std::string> asked;
            c.apply_receiver = [&](const std::string& id, int) { asked.push_back(id); return std::string(); };
            m.backend.recordings = {{"c.mp4", 3}, {"b.mp4", 2}, {"a.mp4", 1}};   // newest first, as the card lists them
            c.set_scene(SceneMode::GalleryBrowse);
            const auto at_rest = [&] { const auto p = m.gallery_place(); return p.k == 1 && p.scroll == float(m.gallery_selected) && p.gap == 0; };
            check(m.gallery_selected == 3 && m.gallery_tile == Model::GalleryTile::Live && at_rest(),
                  "the strip opens on the live tile, already in place");
            c.key(Key::Left);
            check(m.gallery_selected == 2 && m.gallery_selected_name == "c.mp4" && at_rest(), "left of the live tile: the newest recording, at once");
            for (int i = 0; i < 5; ++i) c.key(Key::Left);
            check(m.gallery_selected == 0 && m.gallery_selected_name == "a.mp4", "the oldest at the left end");
            for (int i = 0; i < 9; ++i) c.key(Key::Right);
            check(m.gallery_selected == 4 && m.gallery_tile == Model::GalleryTile::Stats, "STATS at the right end");
            c.key(Key::Down);
            check(asked.empty() && m.gallery_delete_name.empty(), "STATS: nothing to delete");
            c.key(Key::Enter);
            check(m.stats_open && m.scene == SceneMode::GalleryBrowse && m.stats_window == 2, "OK on STATS opens the stats page, 10 s");
            c.key(Key::Up); c.key(Key::Right);
            check(m.stats_open && m.stats_window == 1 && m.gallery_selected == 4, "the page has the keys: up closer in, the strip stays");
            c.key(Key::Back);
            check(!m.stats_open && m.scene == SceneMode::GalleryBrowse && m.gallery_tile == Model::GalleryTile::Stats,
                  "Back: the strip again, on STATS");
            c.key(Key::Left); c.key(Key::Down);
            check(m.gallery_delete_name.empty(), "the live tile has nothing to delete");
            c.key(Key::Left); c.key(Key::Down);
            check(m.gallery_delete_name == "c.mp4" && !m.gallery_delete_chosen, "Down on a recording asks to delete it, CANCEL lit");
            c.key(Key::Back);
            check(m.gallery_delete_name.empty() && m.scene == SceneMode::GalleryBrowse, "Back closes it, the strip stays");
            c.key(Key::Enter);
            check(m.scene == SceneMode::GalleryPlayback && asked.back() == "play:c.mp4", "OK plays it");
            c.key(Key::Back);
            check(m.scene == SceneMode::GalleryBrowse && m.gallery_selected == 2 && at_rest(),
                  "Back from playback: the strip, on the same recording");
            // A recording saved meanwhile: it goes in left of the live tile; the selection stays.
            m.backend.recordings.insert(m.backend.recordings.begin(), {"d.mp4", 4});
            c.gallery_listed();
            check(m.gallery_selected == 2 && m.gallery_selected_name == "c.mp4" && at_rest(),
                  "a new recording leaves the selection where it was");
            c.key(Key::Right); c.key(Key::Right);
            check(m.gallery_tile == Model::GalleryTile::Live && m.gallery_selected == 4, "the live tile moved right");
            m.backend.recordings.insert(m.backend.recordings.begin(), {"e.mp4", 5});
            c.gallery_listed();
            check(m.gallery_selected == 5 && at_rest(), "on the live tile it stays on it");
            // Deleted (here or elsewhere): the next newer one takes its place.
            for (int i = 0; i < 4; ++i) c.key(Key::Left);
            check(m.gallery_selected_name == "b.mp4", "b selected");
            m.backend.recordings.erase(m.backend.recordings.begin() + 3);
            c.gallery_listed();
            check(m.gallery_selected == 1 && m.gallery_selected_name == "c.mp4" && at_rest(),
                  "a deleted recording's place goes to the next newer, at once");
            c.key(Key::Back);
            check(m.scene == SceneMode::Live && m.hud_visible(), "Back: the live picture and its HUD, at once");
            c.set_scene(SceneMode::GalleryBrowse); c.key(Key::Enter);
            check(m.scene == SceneMode::Live, "OK on the live tile closes too");
            // An empty card: the live and STATS tiles only.
            m.backend.recordings.clear(); c.set_scene(SceneMode::GalleryBrowse);
            check(m.gallery_selected == 0 && m.gallery_tiles() == 2, "no recordings: live and STATS");
            c.key(Key::Left); c.key(Key::Record);
            check(m.gallery_selected == 0 && m.gallery_delete_name.empty(), "nothing left of it, nothing to delete");
            // The shared geometry: the selected tile in the middle, the live
            // one filling the screen at k = 0, its neighbours 66% apart.
            const gallery::Rect full{960, 540, 1920, 1080};
            gallery::Place p; p.scroll = 3; p.sel = 3; p.k = 1;
            const auto mid = gallery::tile_rect(p, 3, true, 1920, 1080, full);
            const auto left = gallery::tile_rect(p, 2, false, 1920, 1080, full);
            check(std::fabs(mid.x - 960) < 0.01f && std::fabs(mid.w - 1152) < 0.01f && std::fabs(mid.y - 453.6f) < 0.01f &&
                  std::fabs(left.x - (960 - 1267.2f)) < 0.01f, "tiles 60% wide, 66% apart, centred at 42%");
            p.k = 0;
            const auto whole = gallery::tile_rect(p, 3, true, 1920, 1080, full);
            check(whole.w == 1920 && whole.h == 1080 && whole.x == 960, "the live tile is the whole picture at k = 0");
            check(gallery::stamp_label("fpvOS_20261003_164012.mp4") == "2026-10-03  16:40:12" &&
                  gallery::stamp_label("clip.mp4").empty() && gallery::duration_label(67) == "1:07" &&
                  gallery::duration_label(3723) == "1:02:03" && gallery::size_label(43u << 20) == "43 MB", "the tiles' words");
        }
        // AIR UNIT > SERIAL's rates, as the VRX Pro measures them: twice a
        // second, only with the tab open, over the time since the last.
        {
            SerialTelemetry s; SerialRate r;
            s.frames = 10; s.bytes = 100;
            r.update(s, 1000000, false);
            check(r.at_us == 0, "no measuring with the SERIAL tab shut");
            r.update(s, 1000000, true);
            check(r.at_us == 1000000 && s.frame_rate == 0, "the first measurement only starts the count");
            s.frames = 20; s.bytes = 200;
            r.update(s, 1400000, true);
            check(s.frame_rate == 0 && r.frames == 10, "not again within half a second");
            r.update(s, 1500000, true);
            check(std::fabs(s.frame_rate - 20) < 0.01f && std::fabs(s.byte_rate - 200) < 0.01f, "10 frames in 0.5 s: 20/s");
            s.frames = 24; s.bytes = 240;
            r.update(s, 3000000, false);
            r.update(s, 3500000, true);
            check(std::fabs(s.frame_rate - 2) < 0.01f, "a shut tab's gap counted in the next: 4 frames in 2 s");
        }
        std::puts("PASS: rows applied on OK or as they are stepped, and a receiver's own controls");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
