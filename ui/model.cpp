#include "ui/model.hpp"
#include "ui/menu_rows.hpp"
#include "ui/msp_names.hpp"
#include "ui/hud_theme.hpp"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sstream>
#include <stdexcept>

namespace kestrel_ui {
namespace {
MenuRow reading(std::string id, std::string name, std::string value, std::string help) {
    MenuRow row;
    row.name = std::move(name); row.value = std::move(value); row.id = std::move(id); row.help = std::move(help);
    return row;
}
}
const char* key_name(Key key) {
    static const char* names[] = {"menu", "up", "down", "left", "right", "enter", "back", "quit", "record"};
    return names[static_cast<unsigned>(key)];
}
bool parse_key(const std::string& text, Key& key) {
    if (text.size() > 32) return false;
    std::string normalized;
    for (unsigned char c : text) normalized += char(std::tolower(c));
    while (!normalized.empty() && std::isspace(static_cast<unsigned char>(normalized.back()))) normalized.pop_back();
    size_t first = normalized.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return false;
    normalized.erase(0, first);
    if (normalized == "ok" || normalized == "return") normalized = "enter";
    if (normalized == "esc" || normalized == "cancel") normalized = "back";
    if (normalized == "rec") normalized = "record";
    for (unsigned i = 0; i <= unsigned(Key::Record); ++i) if (normalized == key_name(static_cast<Key>(i))) { key = static_cast<Key>(i); return true; }
    return false;
}
std::string Model::status(uint64_t now) const {
    if (backend.media.video_monitored && backend.media.video_fresh(now)) return "RECEIVING VIDEO";
    const auto& telemetry = backend.vrx;
    if (!telemetry.fresh(now)) return telemetry.stamp_us ? "BACKEND STALE" : "WAITING FOR BACKEND";
    if (!telemetry.connected) return "NO RF LINK";
    if (telemetry.mcs < 0) return "LINK UP / NO VALID MCS";
    if (backend.media.video_monitored) return backend.media.video_fresh(now) ? "RECEIVING VIDEO" : "RF CONNECTED / WAITING FOR VIDEO";
    return "RF CONNECTED / VIDEO UNVERIFIED";
}
bool Model::show_status(uint64_t now) const {
    if(scene==SceneMode::GalleryPlayback)return false;
    // Decoded video is independent of RF telemetry (including recorded replay).
    // Never cover a fresh picture with the opaque idle scene.
    return backend.media.video_monitored ? !backend.media.video_fresh(now) : !backend.vrx.link_valid(now);
}
RcSignal Model::rc_signal(uint64_t now) const {
    const auto& flight = backend.flight;
    if (!flight.stamp_us || now < flight.stamp_us || now - flight.stamp_us >= 2000000) return {};
    // RSSI is signal strength, not packet delivery quality. Keep the source
    // distinct and prefer real LQ when a backend supplies it, including 0% LQ.
    if (flight.have_lq && flight.lq_pct >= 0 && flight.lq_pct <= 100)
        return {RcSource::LinkQuality, flight.lq_pct};
    if (flight.have_rssi && flight.rssi_pct >= 0 && flight.rssi_pct <= 100)
        return {RcSource::Rssi, flight.rssi_pct};
    return {};
}
SceneMode Model::scene_mode() const {
    if (scene == SceneMode::GalleryBrowse || scene == SceneMode::GalleryPlayback) return scene;
    return menu_open ? SceneMode::Menu : SceneMode::Live;
}
bool Model::hud_visible() const {
    const auto mode = scene_mode();
    return mode == SceneMode::Live || mode == SceneMode::Menu ||
        (mode == SceneMode::GalleryPlayback && playback_hud_enabled && bool(backend.playback_hud));
}
const char* Model::tab_name(int t) {
    static const char* names[] = {"VIDEO", "RADIO", "HUD", "DISPLAY", "DVR", "SYSTEM", "INFO", "SERIAL", "ALERTS"};
    return names[t >= 0 && t < 9 ? t : 0];
}
std::vector<int> Model::side_tabs(int side) const {
    // ALERTS (8, numbered last so no other tab moves) before SYSTEM.
    if (side == 0) return {2, 3, 4, 8, 5};
    // The analog receiver's: its picture (VIDEO), its radio, its signal (INFO);
    // there is no air unit to set or ask.
    if (menu.analog.on) return {0, 1, 6};
    return backend.vrx.connected ? std::vector<int>{0, 1, 7, 6} : std::vector<int>{1, 7, 6};
}
int Model::remembered_section() const {
    const auto tabs = side_tabs();
    const int side_ = side == 1 ? 1 : 0;
    for (int t : {remembered_tab_[side_], menu.first_tab[side_]})
        if (std::find(tabs.begin(), tabs.end(), t) != tabs.end()) return t;
    return tabs.front();
}
int Model::first_row(uint64_t now) const {
    const auto items = rows(now);
    for (size_t i = 0; i < items.size(); ++i) if (!items[i].heading) return int(i);
    return 0;
}
bool Model::focus_row(const std::string& id, uint64_t now) {
    const int was_side = side, was_tab = tab;
    for (int s : {0, 1}) {
        side = s;
        for (int t : side_tabs()) {
            tab = t;
            const auto items = rows(now);
            for (size_t i = 0; i < items.size(); ++i)
                if (!items[i].heading && items[i].id == id) {
                    remembered_tab_[s] = t; selected = int(i); ++menu_version;
                    return true;
                }
        }
    }
    side = was_side; tab = was_tab;
    return false;
}
HudCaps Model::hud_caps(uint64_t now) const {
    HudCaps caps = menu.hud;
    if (caps.styles.empty()) caps.styles = hud_style == "vector" ? vector_styles() : canopy_arena_styles();
    caps.betaflight_assets = backend.bf_available;
    caps.supply_mv = now && backend.vrx.local_fresh(now) ? backend.vrx.voltage_mv : 0;
    return caps;
}
gnd::LinkRange Model::link_range(uint64_t now) const {
    return gnd::link_range(backend.vrx.link_valid(now), backend.vrx.mcs, backend.link.bandwidth_step,
                           backend.link.air_power_mw, backend.link.air_live_dbm);
}
std::vector<MenuRow> Model::rows(uint64_t now) const {
    // Labels/order/help mirror hud/osd_menu_rows.cpp. Do not give a control a
    // pretend value or accept an edit when this platform cannot apply it.
    auto unavailable = [&](std::string id, std::string name, std::string help) {
        const auto found = backend.controls.find(id);
        if (found != backend.controls.end()) {
            const auto& c = found->second;
            auto row = reading(id, name, c.known ? c.text : "--", help);
            for (const auto& option : c.choices) row.options.push_back(option.label);
            if (c.known && !c.choices.empty()) {
                int index = setting(id);
                row.value = index >= 0 && index < int(c.choices.size()) ? c.choices[index].label : std::to_string(c.value);
            }
            row.action = c.action && c.enabled;
            row.editable = c.enabled && !c.action && c.choices.size() > 1;
            row.disabled = !c.enabled;
            row.live = c.live;
            row.warning = c.warning;
            row.hint = c.hint;
            if (!c.help.empty()) row.help = c.help;
            if (const int at = c.known ? setting(id) : -1; at >= 0 && at < int(c.choice_help.size()) && !c.choice_help[at].empty())
                row.help = c.choice_help[at];
            if (!c.reason.empty()) row.help += (row.help.empty() ? "" : " ") + c.reason;
            return row;
        }
        auto row = reading(std::move(id), std::move(name), "UNAVAILABLE", std::move(help));
        row.disabled = true;
        row.help += " Not yet supported on Ascent.";
        return row;
    };
    auto heading = [](const char* name) {
        auto row = reading(name, name, "", ""); row.heading = true; return row;
    };
    const auto& serial = backend.serial;
    // The analog receiver's tabs (ui/menu_rows.hpp), all its own rows.
    if (side == 1 && analog_tab(menu.analog, tab)) {
        std::vector<MenuRow> result;
        for (const auto& row : analog_rows(tab, menu.analog)) result.push_back(unavailable(row.id, row.name, row.help));
        return result;
    }
    if (tab == 0) {
        // The shared VIDEO tab (ui/menu_rows.hpp): each row where
        // receiver_controls lists it (Scene not on an air unit without it).
        VideoCaps caps = menu.video;
        if (!menu.own_lists) {
        caps.strips = backend.controls.count("Strips");
        caps.max_exposure = backend.controls.count("Max Exposure");
        caps.anti_flicker = backend.controls.count("Anti-Flicker");
        caps.aspect = backend.controls.count("Aspect Ratio");
        caps.field_of_view = backend.controls.count("Field of View");
        caps.scene = !backend.controls.count("Rotate") || backend.controls.count("Scene");
        }
        std::vector<MenuRow> result;
        for (const auto& row : video_rows(caps)) result.push_back(unavailable(row.id, row.name, row.help));
        return result;
    }
    if (tab == 1) {
        // The shared RADIO tab: the rows receiver_controls has, linked or not.
        RadioCaps caps = menu.radio;
        if (!menu.own_lists) {
        caps.linked = backend.vrx.link_valid(now);
        caps.max_mcs = backend.controls.count("max_mcs");
        caps.max_bw = backend.controls.count("max_bw");
        caps.link_profile = backend.controls.count("link_profile");
        const auto fw = backend.controls.find("radio_firmware");
        caps.open8030 = fw != backend.controls.end() && fw->second.text == "OPEN8030";
        }
        std::vector<MenuRow> result;
        for (const auto& row : radio_rows(caps)) result.push_back(unavailable(row.id, row.name, row.help));
        return result;
    }
    if (tab == 2) {
        // The shared HUD tab (ui/menu_rows.hpp); the trick rows are this
        // receiver's controls.
        std::vector<MenuRow> result;
        for (auto& row : hud_rows(preferences(), hud_caps(now))) {
            if (!row.external) result.push_back(std::move(row));
            else if (row.id == "trick_mode") result.push_back(unavailable(row.id, row.name, row.help));
            else if (row.id == "trick_library" && backend.trick_library) result.push_back(unavailable(row.id, row.name, row.help));
            else if (row.id == "analog_hud") result.push_back(unavailable(row.id, row.name, row.help));
        }
        return result;
    }
    if (tab == 3) {
        // The shared DISPLAY tab (ui/menu_rows.hpp); the screen's rows are
        // this receiver's.
        std::vector<MenuRow> result;
        for (auto& row : display_rows(preferences(), menu.display)) {
            if (!row.external) { result.push_back(std::move(row)); continue; }
            // The receiver's own control where it has one; else the AR9311's.
            if (row.id != "screen_mode" && row.id != "picture_size" && backend.controls.count(row.id))
                result.push_back(unavailable(row.id, row.name, row.help));
            else if (row.id == "bg_video")
            {
                // OFF, as the VRX Pro's with it off: this receiver has no
                // video to put behind the idle screen.
                auto off = reading("bg_video", row.name, "OFF",
                                   "No video behind the idle screen on this receiver: its artwork is drawn still.");
                off.disabled = true;
                result.push_back(std::move(off));
            }
            else if (row.id == "picture_size")
                result.push_back(backend.controls.count("picture_size")
                    ? unavailable("picture_size", row.name, "Shrink the picture and HUD if your optics clip the edges. The screen restarts to take the new size.")
                    : reading("picture_size", row.name, "FULL", "Picture Size needs this receiver's own control."));
            else if (row.id == "screen_mode")
                result.push_back(backend.controls.count("screen_mode")
                    ? unavailable("screen_mode", row.name, kScreenModeHelp)
                    : reading("screen_mode", row.name, screen_mode, "The current HDMI output mode."));
            else if (row.id == "frame_mode")
                result.push_back(reading("frame_mode", row.name, "FULL DECODE", "The decoder receives whole pictures; only complete decoded frames are displayed."));
        }
        return result;
    }
    if (tab == 4) {
        // The shared DVR tab (ui/menu_rows.hpp): the recorder's rows.
        std::vector<MenuRow> result;
        for (const auto& row : dvr_rows(menu.dvr, preferences())) {
            if (row.id == "rec_on_arm") result.push_back(row);
            else if (row.id == "dvr_source" && !backend.controls.count(row.id)) result.push_back(reading(row.id, row.name, "FPV STREAM", row.help));
            else result.push_back(unavailable(row.id, row.name, row.help));
        }
        return result;
    }
    if (tab == 5) {
        // The shared SYSTEM tab (ui/menu_rows.hpp); the region's rows are the
        // receiver's controls (ui/region_controls.hpp).
        const auto zone = backend.controls.find("timezone");
        std::vector<MenuRow> result;
        for (auto& row : system_rows(zone == backend.controls.end() ? -1 : zone->second.value, menu.system,
                                     preferences(), hud_caps(now))) {
            if (row.heading) result.push_back(heading(row.name.c_str()));
            else if (!row.external) result.push_back(std::move(row));   // RC Stick control, Debug: ours
            else if (backend.controls.count(row.id)) result.push_back(unavailable(row.id, row.name, row.help));
            else if (row.id == "build") result.push_back(reading("build", row.name, build, row.help));
            else if (row.id == "version") result.push_back(reading("version", row.name, version, row.help));
            else if (row.id == "decoder") result.push_back(reading("decoder", row.name, decoder, row.help));
            else if (row.id == "wifi") result.push_back(reading("wifi", row.name, "N/A", "The native Ascent image has no WiFi AP or spectator video service."));
            else result.push_back(unavailable(row.id, row.name, row.help));
        }
        return result;
    }
    if (tab == 8) return alerts_rows(preferences(), hud_caps(now), menu.beeper);   // the shared ALERTS tab (ui/menu_rows.hpp)
    if (tab == 6) {
        // Stock's placeholders until the air unit has said.
        auto info = [&](const char* key, const char* none = "--") {
            auto it=backend.air_info.find(key); return it==backend.air_info.end() || it->second.empty()?std::string(none):it->second; };
        std::vector<MenuRow> rows{heading("AIR UNIT"),
            reading("model","Model",info("model"),"The air unit on the other end of the link, as it reports itself."),
            reading("hw_version","HW Version",info("hw_version","-.-"),"As stock shows it: the board's version, then the RF board's."),
            reading("sn","SN",info("sn","--------"),"As stock shows it: the model, then the radio chip's ID. Caddx's air app always reports 0 there, so an Ascent reads H_Sky_000000."),
            reading("sw_version","SW Version",info("sw_version","-.-.-"),"The Caddx firmware on the air unit, as stock shows it. With fpvOS it is the stock firmware fpvOS runs on.")};
        // The VRX Pro's FPVOS block (hud/osd_menu_rows.cpp): only when
        // kestrel-air says what it is, with the same names and values.
        auto have = [&](const char* key) { const auto it=backend.air_info.find(key); return it!=backend.air_info.end() && !it->second.empty(); };
        if (have("os") || have("ver") || have("radio") || have("radiofw") || have("kernel") || have("sensor")) {
            auto value = [&](const char* key) { return have(key) ? info(key) : std::string("--"); };
            std::string air_app = value("ver");
            if (have("ver") && have("proto")) air_app += " (protocol " + info("proto") + ")";
            std::string firmware = value("radiofw");
            if (firmware == "open8030") firmware = "Open8030";
            else if (firmware == "stock") firmware = "Stock";
            rows.push_back(heading("FPVOS"));
            rows.push_back(reading("os","fpvOS",value("os"),"The fpvOS air image the unit was flashed with."));
            rows.push_back(reading("ver","kestrel-air",air_app,"fpvOS's air app: it runs the camera and the radio in place of Caddx's."));
            rows.push_back(reading("radio","Radio Driver",have("radio") ? "ar_libre " + info("radio") : "--","What drives the AR8030 radio on the air unit."));
            rows.push_back(reading("radiofw","Radio Firmware",firmware,"What runs on the air unit's AR8030 radio chip: the stock firmware, or Open8030, the open one (Lite and Lite+)."));
            rows.push_back(reading("kernel","Kernel",value("kernel"),"The air unit's Linux kernel (the stock one)."));
            rows.push_back(reading("sensor","Camera",value("sensor"),"The camera's image sensor."));
            if (have("caps")) {
                rows.push_back(heading("CAPABILITIES"));
                rows.push_back(reading("caps","Capabilities",info("caps"),"What this air unit has on, as it names it."));
            }
        }
        // The receiver's own readings where it gives them.
        for (auto& row : rows)
            if (!row.heading && backend.controls.count(row.id)) row = unavailable(row.id, row.name, row.help);
        return rows;
    }
    // Counted here from the telemetry stream the air unit relays (nothing
    // extra is sent for it); "--" with no link.
    const bool linked = backend.vrx.link_valid(now);
    char frames[48] = "--", data[32] = "--";
    if (linked) {
        std::snprintf(frames, sizeof(frames), "%llu  (%.0f/s)", (unsigned long long)serial.frames, serial.frame_rate);
        if (serial.byte_rate >= 1000.0f) std::snprintf(data, sizeof(data), "%.1f KB/s", serial.byte_rate / 1000.0f);
        else std::snprintf(data, sizeof(data), "%.0f B/s", serial.byte_rate);
    }
    std::vector<MenuRow> rows{heading("FLIGHT CONTROLLER"),
        reading("receiving", "Receiving", !linked ? "--" : serial.fresh(now) ? "MSP" : "NOTHING", "Whether MSP frames from the flight controller are coming in now."),
        reading("frames", "Frames", frames, "MSP frames received and understood, with the rate."),
        reading("data", "Data", data, "Flight controller frames arriving, in bytes a second.")};
    // The receiver's own readings where it gives them.
    for (auto& row : rows)
        if (!row.heading && backend.controls.count(row.id)) row = unavailable(row.id, row.name, row.help);
    return rows;
}
int Model::setting(const std::string& id) const {
    if (const auto c = backend.controls.find(id); c != backend.controls.end()) {
        const auto preview = receiver_preview_.find(id);
        const int value = preview == receiver_preview_.end() ? c->second.value : preview->second;
        for (size_t i=0;i<c->second.choices.size();++i) if (c->second.choices[i].value==value) return int(i);
        return -1;
    }
    if (const int c = hud_choice(preferences(), id, hud_caps(0)); c >= 0) return c;
    if (const int c = display_choice(preferences(), id); c >= 0) return c;
    if (const int c = alerts_choice(preferences(), id, hud_caps(0), menu.beeper); c >= 0) return c;
    if (id == "repeat") return key_repeat ? 1 : 0;
    if (id == "fps") return fps - 1;
    return 0;
}
void Model::set_setting(const std::string& id, int value) {
    if (const auto c = backend.controls.find(id); c != backend.controls.end()) {
        if (value >= 0 && value < int(c->second.choices.size())) receiver_preview_[id]=c->second.choices[value].value;
        else receiver_preview_.erase(id);
        return;
    }
    if (auto p = preferences(); set_hud_choice(p, id, value, hud_caps(0)) || set_display_choice(p, id, value) ||
                                         set_alerts_choice(p, id, value, hud_caps(0), menu.beeper)) set_preferences(p);
    else if (id == "repeat") key_repeat = value != 0;
    else if (id == "fps") fps = std::clamp(value + 1, 1, 60);
}
void Model::set_preferences(const UiPreferences& p) {
    if (p.theme < 0 || p.theme >= hud_theme_count() || p.hud < 0 || p.hud > 3 || p.fps < 1 || p.fps > 60 || p.clock<0 || p.clock>4 || p.dynamic<0 || p.dynamic>3 || p.ui_scale<5 || p.ui_scale>20 ||
        p.battery<0 || p.battery>1 || p.battery_cells<0 || p.battery_cells>6 ||
        p.voltage_offset_mv<-1000 || p.voltage_offset_mv>1500 || (p.voltage_offset_mv%50)!=0 ||
        !hud_place::valid_height(p.hud_height) || !hud_place::valid_inset(p.hud_inset))
        throw std::invalid_argument("Invalid UI preferences");
    for (int side = 0; side < 2; ++side)
        for (int i = 0; i < canopy::kSlots; ++i) {
            const auto f = p.canopy_layout.at(side, canopy::Slot(i));
            const auto* info = canopy::field_info(f);
            if (f != canopy::Field::None && (!info || info->kind != canopy::slot_kind(canopy::Slot(i))))
                throw std::invalid_argument("Invalid canopy layout");
        }
    canopy_layout = p.canopy_layout;
    theme = p.theme; fps = p.fps; key_repeat = p.repeat; show_hud = p.hud != 0; if (p.hud) hud_overlay = p.hud; hud_warnings = p.hud_warnings; per_cell = p.per_cell;
    clock=p.clock;
    bf_osd=p.bf_osd;debug=p.debug;dynamic=p.dynamic;
    ui_scale=p.ui_scale; hud_height=p.hud_height; hud_inset=p.hud_inset; link_edge_warning=p.link_edge_warning; fps_counter=p.fps_counter;
    battery=p.battery; battery_cells=p.battery_cells; voltage_offset_mv=p.voltage_offset_mv;
    beeps=p.beeps & kBeepAll; supply_warning=p.supply_warning; rec_indicator=p.rec_indicator; rec_on_arm=p.rec_on_arm; startup_beep=p.startup_beep; stick_menu=p.stick_menu;
}
std::string Model::clock_text(std::time_t wall_time,uint64_t now) const {
    if(!hud_visible() || !clock || (clock<=2 && !show_status(now))) return {};
    std::tm tm{};
    if(!localtime_r(&wall_time,&tm)) return {};
    return kestrel_ui::clock_text(tm,clock%2==0);   // every receiver's words (ui/idle_screen.hpp)
}
bool Model::edit_intact() const {
    const auto menu = rows(monotonic_us());
    return tab == edit_tab_ && selected >= 0 && selected < int(menu.size()) && menu[selected].editable && menu[selected].id == edit_id_;
}
int Model::option_index() const { return stage == MenuStage::Edit ? setting(edit_id_) : 0; }
std::string Model::selected_help(uint64_t now) const {

    const auto menu = rows(now);
    if (selected < 0 || selected >= int(menu.size())) return "";
    const auto& row = menu[selected];
    std::string help = row.help;
    const auto changed = pending_.find(row.id);
    if (changed != pending_.end() && changed->second >= 0 && changed->second < int(row.options.size()))
        help = "Pending: " + row.options[changed->second] + " -> " + row.value + ". OK applies it.\n" + help;
    return feedback.empty() ? help : feedback;
}
std::string Model::describe() const {
    std::ostringstream out;
    out << "OK open=" << menu_open << " stage=" << (!menu_open ? "closed" : stage == MenuStage::Pick ? "pick" : stage == MenuStage::Browse ? "browse" : "edit")
        << " side=" << (side ? "air" : "ground") << " tab=" << tab_name(tab) << " row=" << selected
        << " theme=" << hud_theme_at(theme).name << " fps=" << fps << " repeat=" << key_repeat
        << " keys=" << key_count << " last=" << last_key << " hud_pid=" << hud_pid << " hud_restarts=" << hud_restarts
        << " vrx_temp_c=" << (backend.vrx.cpu_temperature_x100 == Telemetry::unavailable ? std::string("--")
                              : std::to_string(backend.vrx.cpu_temperature_x100 / 100))
        << " video_fps=" << backend.video.fps << " latency_ms=" << backend.video.latency_ms
        << " idle_shown=" << show_status(monotonic_us())
        << " backend_connected=" << backend.service.connected << " backend_session=" << backend.service.session
        << " backend_caps=" << backend.service.capabilities << " provider_connected=" << backend.service.provider_connected
        << " msp_frames=" << backend.serial.frames << " pack_valid=" << backend.flight.have_pack_v
        << " pack_v=" << (backend.flight.have_pack_v ? backend.flight.pack_v : -1.0f)
        << " scene=" << int(scene_mode()) << " recording=" << backend.media.recording
        << " gallery_selected=" << gallery_selected << " delete_confirm=" << !gallery_delete_name.empty()
        << " gallery_count=" << backend.recordings.size()
        << " delete_chosen=" << gallery_delete_chosen
        << " playing=" << backend.media.playing << " paused=" << backend.playback_paused
        << " seeking=" << backend.playback_seeking << " duration_us=" << backend.playback_duration_us
        << " playback_controls=" << playback_controls_visible
        << " playback_us=" << backend.playback_position_us << " recorded_hud=" << bool(backend.playback_hud)
        << " playback_hud=" << playback_hud_enabled << " playback_dx=" << backend.playback_dx
        << " playback_bank=" << backend.playback_bank << " playback_warning=" << backend.playback_warning;
    return out.str();
}
MenuView Model::view(uint64_t now) const {
    MenuView v;
    v.rows = rows(now);
    v.pending.reserve(v.rows.size());
    for (const auto& r : v.rows) v.pending.push_back(pending(r.id));
    v.tab = tab;
    v.selected = selected;
    v.editing = stage == MenuStage::Edit;
    v.option = option_index();
    v.help = selected_help(now);
    return v;
}

} // namespace kestrel_ui
