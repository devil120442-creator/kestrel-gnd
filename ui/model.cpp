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
    if (backend.media.video_monitored && backend.media.video_fresh(now)) return "接收影像中";
    const auto& telemetry = backend.vrx;
    if (!telemetry.fresh(now)) return telemetry.stamp_us ? "後端過期" : "等待後端";
    if (!telemetry.connected) return "無射頻鏈路";
    if (telemetry.mcs < 0) return "鏈路已連 / 無有效 MCS";
    if (backend.media.video_monitored) return backend.media.video_fresh(now) ? "接收影像中" : "射頻已連 / 等待影像";
    return "射頻已連 / 影像未驗證";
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
    static const char* names[] = {"影像", "無線電", "HUD", "顯示", "DVR", "系統", "資訊", "串列", "警示"};
    return names[t >= 0 && t < 9 ? t : 0];
}
std::vector<int> Model::side_tabs() const {
    // ALERTS (8, numbered last so no other tab moves) before SYSTEM.
    if (side == 0) return {2, 3, 4, 8, 5};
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
        auto row = reading(std::move(id), std::move(name), "不可用", std::move(help));
        row.disabled = true;
        row.help += " Ascent 尚未支援。";
        return row;
    };
    auto heading = [](const char* name) {
        auto row = reading(name, name, "", ""); row.heading = true; return row;
    };
    const auto& serial = backend.serial;
    if (tab == 0) {
        // The shared VIDEO tab (ui/menu_rows.hpp): each row where
        // receiver_controls lists it (Scene not on an air unit without it).
        VideoCaps caps = menu.video;
        if (!menu.own_lists) {
        caps.strips = backend.controls.count("Strips");
        caps.max_exposure = backend.controls.count("Max Exposure");
        caps.anti_flicker = backend.controls.count("Anti-Flicker");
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
        }
        // HUD > Stats (ui_lvgl/view_stats.cpp): only where this receiver offers it;
        // the VRX Pro opens its stats from the gallery's STATS tile instead.
        if (backend.controls.count("stats"))
            result.push_back(unavailable("stats", "統計", "擷取到螢幕延遲、畫面到達均勻度與鏈路：最近 2 秒到 3 分鐘，上下切換時間窗。"));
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
                                   "此接收端待機畫面後無影像：圖案靜態繪製。");
                off.disabled = true;
                result.push_back(std::move(off));
            }
            else if (row.id == "picture_size")
                result.push_back(backend.controls.count("picture_size")
                    ? unavailable("picture_size", row.name, "光學邊緣被裁切時縮小畫面與 HUD，螢幕重啟套用新尺寸。")
                    : reading("picture_size", row.name, "完整", "畫面大小需要此接收機自身控制。"));
            else if (row.id == "screen_mode")
                result.push_back(backend.controls.count("screen_mode")
                    ? unavailable("screen_mode", row.name, kScreenModeHelp)
                    : reading("screen_mode", row.name, screen_mode, "目前 HDMI 輸出模式。"));
            else if (row.id == "frame_mode")
                result.push_back(reading("frame_mode", row.name, "完整解碼", "解碼器接收整張畫面，僅顯示完整解碼幀。"));
        }
        return result;
    }
    if (tab == 4) {
        // The shared DVR tab (ui/menu_rows.hpp): the recorder's rows.
        std::vector<MenuRow> result;
        for (const auto& row : dvr_rows(menu.dvr, preferences())) {
            if (row.id == "rec_on_arm") result.push_back(row);
            else if (row.id == "dvr_source" && !backend.controls.count(row.id)) result.push_back(reading(row.id, row.name, "FPV 串流", row.help));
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
            else if (!row.external) result.push_back(std::move(row));   // Debug, FPS Counter: ours
            else if (backend.controls.count(row.id)) result.push_back(unavailable(row.id, row.name, row.help));
            else if (row.id == "build") result.push_back(reading("build", row.name, build, row.help));
            else if (row.id == "version") result.push_back(reading("version", row.name, version, row.help));
            else if (row.id == "decoder") result.push_back(reading("decoder", row.name, decoder, row.help));
            else if (row.id == "wifi") result.push_back(reading("wifi", row.name, "N/A", "Ascent 原生映像無 WiFi 熱點或觀眾影像服務。"));
            else result.push_back(unavailable(row.id, row.name, row.help));
        }
        return result;
    }
    if (tab == 8) return alerts_rows(preferences(), hud_caps(now), menu.beeper);   // the shared ALERTS tab (ui/menu_rows.hpp)
    if (tab == 6) {
        // Stock's placeholders until the air unit has said.
        auto info = [&](const char* key, const char* none = "--") {
            auto it=backend.air_info.find(key); return it==backend.air_info.end() || it->second.empty()?std::string(none):it->second; };
        std::vector<MenuRow> rows{heading("天空端"),
            reading("model","型號",info("model"),"鏈路另一端天空端，自行回報。"),
            reading("hw_version","硬體版本",info("hw_version","-.-"),"如原廠顯示：主板版本，再射頻板版本。"),
            reading("sn","SN",info("sn","--------"),"如原廠顯示：型號，再無線電晶片 ID。Caddx 天空端程式該處永遠回報 0，所以 Ascent 讀作 H_Sky_000000。"),
            reading("sw_version","軟體版本",info("sw_version","-.-.-"),"天空端 Caddx 韌體，如原廠顯示。用 fpvOS 時是其底層原廠韌體。")};
        // The VRX Pro's FPVOS block (hud/osd_menu_rows.cpp): only when
        // kestrel-air says what it is, with the same names and values.
        auto have = [&](const char* key) { const auto it=backend.air_info.find(key); return it!=backend.air_info.end() && !it->second.empty(); };
        if (have("os") || have("ver") || have("radio") || have("radiofw") || have("kernel") || have("sensor")) {
            auto value = [&](const char* key) { return have(key) ? info(key) : std::string("--"); };
            std::string air_app = value("ver");
            if (have("ver") && have("proto")) air_app += "（協定 " + info("proto") + "）";
            std::string firmware = value("radiofw");
            if (firmware == "open8030") firmware = "Open8030";
            else if (firmware == "stock") firmware = "原廠";
            rows.push_back(heading("FPVOS"));
            rows.push_back(reading("os","fpvOS",value("os"),"此天空端刷入的 fpvOS 映像。"));
            rows.push_back(reading("ver","kestrel-air",air_app,"fpvOS 天空端程式：取代 Caddx 執行相機與無線電。"));
            rows.push_back(reading("radio","無線電驅動",have("radio") ? "ar_libre " + info("radio") : "--","驅動天空端 AR8030 無線電的程式。"));
            rows.push_back(reading("radiofw","無線電韌體",firmware,"天空端 AR8030 無線電晶片上執行的韌體：原廠，或開源 Open8030（Lite 與 Lite+）。"));
            rows.push_back(reading("kernel","核心",value("kernel"),"天空端 Linux 核心（原廠）。"));
            rows.push_back(reading("sensor","相機",value("sensor"),"相機影像感測器。"));
            if (have("caps")) {
                rows.push_back(heading("能力"));
                rows.push_back(reading("caps","能力",info("caps"),"此天空端啟用的功能，如其命名。"));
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
    std::vector<MenuRow> rows{heading("飛控"),
        reading("receiving", "接收中", !linked ? "--" : serial.fresh(now) ? "MSP" : "無", "飛控 MSP 幀目前是否正在進來。"),
        reading("frames", "幀", frames, "已接收並理解的 MSP 幀，含速率。"),
        reading("data", "資料", data, "飛控幀到達速率，位元組每秒。")};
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
        p.voltage_offset_mv<-1000 || p.voltage_offset_mv>1500 || (p.voltage_offset_mv%50)!=0)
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
    ui_scale=p.ui_scale; link_edge_warning=p.link_edge_warning; fps_counter=p.fps_counter;
    battery=p.battery; battery_cells=p.battery_cells; voltage_offset_mv=p.voltage_offset_mv;
    beeps=p.beeps & kBeepAll; supply_warning=p.supply_warning; rec_indicator=p.rec_indicator; rec_on_arm=p.rec_on_arm;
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
        help = "待套用：" + row.options[changed->second] + " -> " + row.value + "。按 OK 套用。\n" + help;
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
