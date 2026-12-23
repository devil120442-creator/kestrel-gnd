// The UI simulator's AR9311 half (tools/ui_sim.sh): every scene of
// ui/sim_scenes.hpp drawn by the AR9311s' LVGL engine, its menus filled by
// the app's own controls (app/ascent_controls.hpp) - the states hud_shot
// draws on the VRX Pro's GLES engine (tools/test/hud_shot.cpp).
//
//   kestrel-ui-sim ASSETS OUTDIR [720|1080] [UI_SCALE 5..20]
//
// sim_<picture>.pam each (ui/sim_scenes.hpp's pictures()).
#include "app/ascent_controls.hpp"
#include "tools/test/fake_parts.hpp"
#include "ui/format_card_flow.hpp"
#include "ui/usb_storage_flow.hpp"
#include "ui/sim_scenes.hpp"
#include "ui_lvgl/display.hpp"
#include "ui_lvgl/view.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>

namespace {
// DVR > Format's card, as the VRX Pro's sim finds it on a PC: no helper
// (dvr/format_card.hpp's answer where it is not installed).
struct SimCard {
    struct Result { bool ok = false; std::string text; };
    static Result check() { return {false, "Needs updated fpvOS firmware"}; }
    static Result start() { return check(); }
    static std::string take_result() { return ""; }
    static constexpr unsigned arm_ms = 5000, gap_ms = 300;
};
// DVR > USB Storage's helper likewise (dvr/usb_storage.hpp where it is not
// installed); a scene's state through test_status, as the VRX Pro sim's.
struct SimUsb {
    struct Result { bool ok = false; std::string text; };
    static Result check() { return {false, "Needs updated fpvOS firmware"}; }
    static Result on() { return check(); }
    static Result off() { return check(); }
    static std::string status() { return ""; }
    static void set_away(bool) {}
};
}  // namespace

int main(int argc, char** argv) {
    using namespace kestrel_ui;
    if (argc < 3 || argc > 5) { std::fprintf(stderr, "usage: %s ASSETS OUTDIR [720|1080] [UI_SCALE 5..20]\n", argv[0]); return 2; }
    try {
        const int h = argc >= 4 ? std::stoi(argv[3]) : 1080, w = h == 720 ? 1280 : 1920;
        const int scale = argc >= 5 ? std::stoi(argv[4]) : 10;
        if (scale < 5 || scale > 20) throw std::runtime_error("Unsupported UI scale");
        if (h != 720 && h != 1080) throw std::runtime_error("Unsupported UI profile");
        std::filesystem::create_directories(argv[2]); lv_init();
        // The simulator's scenes, each from the state the one before left,
        // as hud_shot takes them: the menu folded, the scene's state set,
        // its tab opened from the picker as a pilot would, then settled;
        // a scenario's steps put on at their times.
        Display display(w, h, ""); Model model; model.ui_scale=scale; Controller controller(model);
        // No 4 Hz hold, as the VRX Pro's sim (tools/test/hud_shot.cpp).
        controller.set_figure_hold_us(0);
        View view(controller, w, h, argv[1]); uint64_t now = monotonic_us();
        using sim::Link;
        // As the app starts its model (app/ascent_main.cpp), with the
        // version the VRX Pro's sim shows (tools/test/hud_shot.cpp).
        model.build = "2026-01-01 00:00 UTC";
        model.version = std::string("test") + " (" + "0000000" + ")";
        model.decoder = "V4L2 / Wave5";
        model.screen_mode = h == 720 ? "720p60" : "1080p60";
        model.backend.media.video_monitored = true;
        model.backend.service.adapter = "fpvOS native sim";
        model.backend.service.hardware_delegated = false;
        model.backend.vrx.freshness_us = 6000000;
        // The app's menu rows of its own (app/ascent_controls.hpp), on
        // parts that are not radios (tools/test/fake_parts.hpp).
        fake_parts::FakeCamera camera; fake_parts::FakeEncoder encoder; fake_parts::FakeAirRadio air_radio;
        fake_parts::FakeUnit unit; fake_parts::FakeRadio radio;
        radio.s.rf_caps = gnd::RF_CAP_POWER | gnd::RF_CAP_MCS | gnd::RF_CAP_BW | gnd::RF_CAP_CHAN;
        radio.s.max_bw_mhz = 40;   // a receiver's own default (bsp.hpp), as the radio reports it
        // The mode list as sky::kFpvModes (the VRX Pro sim's), by name and need.
        ascent::Controls controls(camera, encoder, air_radio, unit, radio,
                                  {{"720p50",0x40000},{"720p60",0},{"720p90",0x4000},{"720p100",0},{"864p120",0x40},{"864p144",0x100},
                                   {"1080p50",0x40000},{"1080p60",0},{"1080p100",0},{"1080p120",0x20000}});
        ascent::Controls::menu_caps(model, true);
        controller.apply_receiver = [&](const std::string& id, int value) { return controls.apply(id, value, model, now); };
        FormatCardFlow<SimCard> format_card;
        UsbStorageFlow<SimUsb> usb_storage;
        ascent::ControlFacts facts;
        // The modes a 1080p60 screen offers here (display::AscentMode ids), as
        // the VRX Pro sim's screen lists them (tools/test/hud_shot.cpp).
        {
            const int lo = h == 1080 ? 720 : 1080;
            facts.screen_mode_id = h * 1000 + 60;
            facts.screen_choices = {{h * 1000 + 60, model.screen_mode}, {h * 1000 + 50, std::to_string(h) + "p50"},
                                    {lo * 1000 + 60, std::to_string(lo) + "p60"}};
        }
        // A screen with no EDID ID, as the VRX Pro sim's (it reads none).
        facts.screen_has_id = false;
        facts.sync.clock_follow = true; facts.sync.has_auto = false; facts.sync.camera_fps = 60;
        facts.sync.shown = 4;
        // As the app: the Betaflight glyphs its assets hold, the trick library
        // (HUD > Trick Library; its moves only matter once it is opened), and
        // Trick Score at its default, AUTO (motion::Tricks).
        model.backend.bf_available = view.betaflight_available();
        model.backend.trick_library = std::make_shared<const std::vector<TrickLibraryMove>>();
        facts.trick_mode = 1;
        facts.storage_ready = true; facts.free_bytes = -1;   // no card mounted, as in the VRX Pro sim (Space Left "--")
        facts.recordings_dir = "/media/dvr";
        const sim::Scene* cur = nullptr;
        sim::Scene state{"", ""};
        uint64_t scanned = 0;
        // The flight controller's screen as the VRX Pro sim sends it over the
        // link (hud_shot's fc_screen: MSP DisplayPort, a clear, a frame a
        // line, a draw), counted as the app counts what it parses: SERIAL's
        // Frames and Data read the same stream on both.
        kestrel_ui::SerialRate serial_rate;
        auto fc_screen = [&](const std::vector<std::pair<std::pair<int, int>, const char*>>& lines) {
            auto& s = model.backend.serial;
            s.frames += 2 + lines.size();
            s.bytes += 7 + 7;                                    // clear, draw: 6 bytes of frame and 1 of payload each
            for (const auto& l : lines) s.bytes += 6 + 4 + std::strlen(l.second);
            s.stamp_us = now;
        };
        auto frame = [&] {
            now += 40000;
            // The radio's channel scan while linked (RADIO > Channel opens on one).
            if (cur && state.link == Link::Up && now - scanned >= 500000) {
                scanned = now;
                radio.scan(fake_parts::sim_scan(now / 1000, state.freq_mhz));
            }
            // Linked: the radio, the pictures and the flight controller (its
            // telemetry comes over the link) all heard; lost, the radio alone
            // still reports (that it is not linked).
            // The air unit's camera off for heat: linked, no pictures.
            const bool pictures = cur && state.link == Link::Up && !state.camera_hot;
            if (cur && state.link == Link::Up) {
                model.backend.vrx.stamp_us = now;
                model.backend.flight.stamp_us = now;
            }
            if (pictures) { model.backend.video.stamp_us = now; model.backend.media.video_stamp_us = now; }
            if (cur && state.link == Link::Lost) model.backend.vrx.stamp_us = now;
            // The idle screen and the picture (ui/video_reveal.hpp), as
            // app/ascent_main.cpp: each picture, then No Signal's IDLE SCREEN.
            if (pictures) model.reveal.picture(now, true, state.video_mbps, 0);
            model.reveal.tick(now, true);
            model.backend.vrx.local_stamp_us = now;
            if (cur && state.bf_osd) model.backend.serial.stamp_us = now;
            serial_rate.update(model.backend.serial, now, model.menu_open && model.tab == 7);   // as the app
            radio.s.link.last_update_ms = now / 1000;
            model.backend.service.connected = true;
            model.backend.service.provider_connected = cur && state.link != Link::None;
            facts.recording = model.backend.media.recording;
            facts.video_fresh = model.backend.media.video_fresh(now);
            controls.update(model, facts, now);
            const bool dvr_tab = model.menu_open && model.side == 0 && model.tab == 4;
            format_card.update(dvr_tab, false, now);
            format_card.control(model.backend, now);
            usb_storage.update(dvr_tab, now);
            usb_storage.control(model.backend);
            // Its panel, as app/ascent_main.cpp puts it up.
            model.prompt = usb_storage.prompt();
            controller.tick(now); view.update(now); lv_tick_inc(40); lv_refr_now(display.lv_display());
        };
        // The scene's state put on the model (first: all of it; a step's
        // later: what changed).
        auto put = [&](const sim::Scene& sc, const sim::Scene* was) {
            const bool up = sc.link == Link::Up, known = sc.link != Link::None;
            // A step closing the picker: BACK, as a pilot.
            if (was && was->menu_pick >= 0 && sc.menu_pick < 0 && model.menu_open) controller.key(Key::Back);
            auto& b = model.backend;
            b.vrx.connected = up;
            b.vrx.mcs = up ? sc.mcs_index() : -1;
            b.vrx.frequency_mhz = sc.freq_mhz;
            // The link through the radio's parts, as the app has it
            // (ReceiverControls::update fills the link's figures from them),
            // and as hud_shot gives the VRX Pro's.
            auto& g = radio.s;
            g.link.active = known;
            g.link.state = up ? gnd::kLinkUp : 0;
            g.link.last_update_ms = now / 1000;
            g.link.snr = sc.snr_db;
            g.link.mcs = g.link.rx_mcs_val = sc.mcs_index();
            g.link.rx_data_rate_kbps = uint32_t(sc.link_mbps * 1000.0f);
            g.link.tx_freq = g.link.rx_freq = sc.freq_mhz;
            g.link.bw_step = sc.bw_step();
            g.link.air_pwr_mw = sc.air_mw;
            g.link.gains_cur = sc.gains_cur; g.link.gains_max = sc.gains_max;
            g.link.fec_error = sc.fec_error;
            const bool pictures = up && !sc.camera_hot;   // the camera off for heat: none
            g.video_mbps = pictures ? sc.video_mbps : 0.0f;
            g.dist_m = up ? sc.dist_m : -1;
            unit.s.info.version = unit.s.info.kestrel = known;
            unit.s.vtx_temp_valid = known;
            unit.s.vtx_cpu_c = sc.vtx_c;
            unit.s.vtx_camera_hot = known && sc.camera_hot;
            unit.s.low_power = sc.standby;
            if (!was || was->p1_fov != sc.p1_fov || was->lite_1080p120 != sc.lite_1080p120 ||
                was->lite_1080p50 != sc.lite_1080p50) {
                fake_parts::sim_p1_fov(camera.s, unit.s, sc.p1_fov);
                unit.s.features = 0;
                if (sc.lite_1080p120) fake_parts::sim_lite(camera.s, unit.s, 9);
                if (sc.lite_1080p50) fake_parts::sim_lite(camera.s, unit.s, 6);
                camera.publish();
            }
            radio.publish(); unit.publish();
            // A scene lost from its start was linked before it, on its own
            // figures: what the receiver holds through a loss (LinkDetails::
            // Held) is this scene's, not the last scene's - as the VRX Pro
            // sim, whose radio reports the scene's width throughout.
            if (!was && sc.link == Link::Lost)
                b.link.held = {sc.bw_step(), sc.air_mw, 0, sc.standby, true, 55.0f};
            if (pictures) {
                if (!was || was->link != Link::Up || was->latency_ms != sc.latency_ms) {
                    b.video = {now, 1920, 1080, 60, sc.latency_ms};
                    // Each strip's, as the screen's medians (VideoStats).
                    b.video.nslices = sc.strips >= 2 ? std::min(sc.strips, int(b.video.slice_ms.size())) : 0;
                    for (int k = 0; k < b.video.nslices; k++) b.video.slice_ms[size_t(k)] = sc.strip_ms[k];
                }
                // A scene starts on the picture (the VRX Pro sim settles into
                // it); a link coming up mid-scene zooms in from the idle
                // screen, fed each frame (below) as the app feeds it.
                if (!was) model.assume_live_video(now);
            } else if (!was) {
                // No picture yet in this scene: no size (as the VRX Pro sim,
                // whose decoder gives none before a picture).
                b.video = {};
            }
            // Lost mid-scene: the screen's stats stay as its last picture left
            // them (Ar9311Screen::video_stats), their stamp no longer moving.
            auto& f = b.flight;
            const auto last = f;
            f = {};
            if (sc.link == Link::Lost) {
                // Over the link: the last figures stay, no longer fresh.
                if (was) f = last;
            } else if (known) {
                f.arm = sc.arm;
                f.have_timer = sc.timer_s >= 0; f.timer_s = sc.timer_s < 0 ? 0 : sc.timer_s;
                f.have_cell_v = sc.cell_v > 0; f.cell_v = sc.cell_v;
                f.have_amps = sc.amps > 0; f.amps = sc.amps;
                f.batt_alert = sc.batt_alert;
                f.stamp_us = now;
            } else {
                f.arm = -1;
            }
            ++b.flight_version;
            b.media.recording_direct = sc.rec_direct;
            if (!was || was->recording != sc.recording) {
                b.media.recording = sc.recording;
                b.media.recording_id = sc.recording ? sc.name : "";
            }
            b.wifi_ap = sc.wifi;
            if (!was || was->usb_storage != sc.usb_storage)
                usb_storage.test_status(sc.usb_storage ? "on SD card, 31.9 GB" : "off turned off");
            b.vrx.cpu_temperature_x100 = int(sc.vrx_temp_c * 100); b.vrx.voltage_mv = int(sc.vrx_volts * 1000);
            if (!was || was->theme != sc.theme || was->hud != sc.hud ||
                was->bf_osd != sc.bf_osd || was->debug != sc.debug || was->resources != sc.resources ||
                    was->hud_height != sc.hud_height || was->hud_inset != sc.hud_inset)
                model.set_preferences(sc.prefs());
            b.frame_rate = sc.resources ? sc.ui_rate : "";
            b.resources = sc.res;
            if (!was || was->bf_text != sc.bf_text) {
                b.bf_grid.fill(0);
                for (const auto& l : sc.bf_text) {
                    int col = l.first.second;
                    for (const char* c = l.second; *c; ++c) b.bf_grid[size_t(l.first.first) * 53 + size_t(col++)] = uint16_t(*c);
                }
                if (!sc.bf_text.empty()) fc_screen(sc.bf_text);
            }
        };
        for (const auto& sc : sim::scenes()) {
            if (model.menu_open) { model.menu_open = false; model.stage = MenuStage::Pick; ++model.menu_version; }
            // Arm state and recording let go for a frame (ui/sim_scenes.hpp).
            model.backend.flight.arm = -1; ++model.backend.flight_version;
            model.backend.media.recording = false; model.backend.media.recording_id.clear();
            model.backend.bf_grid.fill(0);
            // The flight controller's screen cleared, over the link: with an
            // air unit there only (as hud_shot).
            if (sc.link != Link::None) fc_screen({});
            frame();
            // The scene starts on the clock's 400 ms grid (ui/sim_scenes.hpp).
            now += (sim::kPhaseUs - now % sim::kPhaseUs) % sim::kPhaseUs;
            cur = &sc;
            const uint64_t t0 = now;
            state = sc.at(0);
            size_t applied = sc.steps_by(0);
            put(state, nullptr);
            // (strip by strip: the AR9311's model has the whole picture's latency only)
            auto step = [&] {
                frame();
                const int ms = int((now - t0) / 1000);
                if (sc.steps_by(ms) != applied) {
                    applied = sc.steps_by(ms);
                    const auto next = sc.at(ms);
                    put(next, &state);
                    state = next;
                }
            };
            step();
            if (sc.menu_tab < 0 && sc.menu_pick >= 0) {
                controller.open_menu(); step();
                controller.key(sc.menu_pick == 0 ? Key::Left : Key::Right); step();
            }
            if (sc.menu_tab >= 0) {
                const std::vector<int> tabs = sc.ground_tab() ? std::vector<int>{2, 3, 4, 8, 5} : std::vector<int>{0, 1, 7, 6};
                controller.open_menu(); step();
                controller.key(sc.ground_tab() ? Key::Left : Key::Right); step();
                controller.key(Key::Enter); step();
                for (int i = 0; i < 5; ++i) { controller.key(Key::Left); step(); }
                for (size_t i = 0; i < tabs.size() && tabs[i] != sc.menu_tab; ++i) { controller.key(Key::Right); step(); }
                for (int i = 0; i < sc.menu_row; ++i) { controller.key(Key::Down); step(); }
            }
            // Taken at its shot times from the start (40 ms frames).
            const auto times = sc.shot_times();
            for (size_t i = 0; i < times.size(); i++) {
                while (now - t0 < uint64_t(times[i]) * 1000 - 20000) step();
                const std::string name = sc.shot_name(i);
                display.dump(std::string(argv[2]) + "/sim_" + name + ".pam");
                std::printf("sim_%s\n", name.c_str());
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
