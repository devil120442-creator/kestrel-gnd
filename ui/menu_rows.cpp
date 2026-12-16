#include "ui/menu_rows.hpp"
#include "ui/hud_theme.hpp"
#include "ui/region_controls.hpp"
#include <algorithm>
#include <cstdio>
#include <utility>

namespace kestrel_ui {
namespace {
MenuRow choice(const char* id, const char* name, int at, std::vector<std::string> options, std::string help) {
    MenuRow row;
    row.id = id; row.name = name; row.help = std::move(help);
    row.value = at >= 0 && at < int(options.size()) ? options[size_t(at)] : "--";
    row.options = std::move(options);
    row.editable = row.options.size() > 1;
    return row;
}
MenuRow external(const char* id, const char* name, const char* help) {
    MenuRow row;
    row.id = id; row.name = name; row.help = help; row.external = true;
    return row;
}
const char* const kOffOn[] = {"OFF", "ON"};
std::vector<std::string> off_on() { return {kOffOn[0], kOffOn[1]}; }

// Voltage Offset: -1.00 V .. +1.50 V in 50 mV, each with the reading it gives
// when there is one.
std::vector<std::string> offsets(int supply_mv) {
    std::vector<std::string> out;
    out.reserve(51);
    for (int mv = -1000; mv <= 1500; mv += 50) {
        char buf[32];
        const char sign = mv < 0 ? '-' : mv > 0 ? '+' : ' ';
        const int a = mv < 0 ? -mv : mv;
        if (supply_mv > 0) {
            const float shown = std::max(0, supply_mv + mv) / 1000.0f;
            if (mv) std::snprintf(buf, sizeof(buf), "%c%d.%02d (%.2fV)", sign, a / 1000, (a % 1000) / 10, shown);
            else std::snprintf(buf, sizeof(buf), "0.00 (%.2fV)", shown);
        } else {
            if (mv) std::snprintf(buf, sizeof(buf), "%c%d.%02dV", sign, a / 1000, (a % 1000) / 10);
            else std::snprintf(buf, sizeof(buf), "0.00V");
        }
        out.emplace_back(buf);
    }
    return out;
}

int style_at(const UiPreferences& p, const HudCaps& caps) {
    const auto& s = caps.styles;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i].hud == p.hud) return int(i);
    // An overlay this receiver has not (ARENA where there is none): the HUD on.
    for (size_t i = 0; i < s.size(); ++i)
        if ((s[i].hud != 0) == (p.hud != 0)) return int(i);
    return 0;
}
} // namespace

std::vector<HudStyleChoice> canopy_styles() { return {{"OFF", 0, false}, {"面板", 1, true}}; }
std::vector<HudStyleChoice> vector_styles() { return {{"OFF", 0, false}, {"向量", 1, false}}; }
std::vector<HudStyleChoice> canopy_arena_styles() {
    return {{"OFF", 0, false}, {"面板", 1, true}, {"記憶體", 2, false}, {"記憶體已滿", 3, false}};
}

int hud_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps) {
    if (id == "hud") return style_at(p, caps);
    if (id == "bf_osd") return p.bf_osd;
    if (id == "per_cell") return p.per_cell ? 0 : 1;
    if (id == "clock") return p.clock;
    if (id == "dynamic") return p.dynamic;
    if (id == "debug") return p.debug;
    if (id == "fps_counter") return p.fps_counter;
    if (id == "rec_on_arm") return p.rec_on_arm;
    return -1;
}

bool set_hud_choice(UiPreferences& p, const std::string& id, int v, const HudCaps& caps) {
    auto in = [&](int n) { return v >= 0 && v < n; };
    if (id == "hud") {
        if (!in(int(caps.styles.size()))) return false;
        p.hud = caps.styles[size_t(v)].hud;
    } else if (id == "bf_osd" && in(2)) p.bf_osd = v;
    else if (id == "per_cell" && in(2)) p.per_cell = v == 0;
    else if (id == "clock" && in(5)) p.clock = v;
    else if (id == "dynamic" && in(4)) p.dynamic = v;
    else if (id == "debug" && in(2)) p.debug = v;
    else if (id == "fps_counter" && in(2)) p.fps_counter = v;
    else if (id == "rec_on_arm" && in(2)) p.rec_on_arm = v;
    else return false;
    return true;
}

std::vector<MenuRow> hud_rows(const UiPreferences& p, const HudCaps& caps) {
    std::vector<MenuRow> rows;
    auto at = [&](const char* id) { return hud_choice(p, id, caps); };
    std::vector<std::string> styles;
    for (const auto& s : caps.styles) styles.push_back(s.label);
    const int style = style_at(p, caps);
    // On a canopy: what it reads and where from, said where the style is chosen.
    const bool canopy = style >= 0 && style < int(caps.styles.size()) && caps.styles[size_t(style)].canopy;
    rows.push_back(choice("hud", "HUD 樣式", style, std::move(styles), canopy
        ? std::string("電池、飛行模式與 GPS 來自飛控（MSP 輪詢），HUD 移動來自相機 IMU。\n鏈路品質仍讀 Betaflight OSD，請在那裡啟用該元素。")
        : std::string("影像上繪製的覆蓋層。")));
    if (caps.betaflight_assets)
        rows.push_back(choice("bf_osd", "Betaflight OSD", at("bf_osd"), off_on(), "在畫面繪製 Betaflight OSD。"));
    else {
        MenuRow row; row.id = "bf_osd"; row.name = "Betaflight OSD"; row.value = "資源缺失";
        row.help = "安裝產生的 Betaflight 字形圖集。";
        rows.push_back(row);
    }
    if (p.hud != 0 && style < int(caps.styles.size()) && caps.styles[size_t(style)].canopy)
        rows.push_back(choice("per_cell", "面板電壓", at("per_cell"), {"每節", "整包"},
            "面板主電壓：每節顯示不隨電池節數改變。"));
    rows.push_back(choice("clock", "時鐘", at("clock"), {"OFF", "僅待機 12H", "僅待機 24H", "開啟 12H", "開啟 24H"},
        "畫面頂部顯示時間的時機與格式。"));
    rows.push_back(choice("dynamic", "動態 HUD", at("dynamic"), {"OFF", "小", "中", "極致"},
        "面板隨相機 IMU 或飛控姿態水平與垂直移動，並保持水平。"));
    rows.push_back(external("trick_mode", "技巧分數",
        "翻滾、橫滾、旋轉與筋斗，讀相機或飛控 IMU 計分顯示於畫面：2.5 秒內的動作組成連招。AUTO 僅解鎖時計分；ON 未解鎖也計分，供桌面測試。"));
    rows.push_back(external("trick_library", "技巧庫",
        "計分讀取的每個動作：示範飛行、飛法、分數與完成次數。"));
    return rows;
}

int display_choice(const UiPreferences& p, const std::string& id) {
    if (id == "theme") return p.theme;
    if (id == "ui_scale") return p.ui_scale - 5;
    return -1;
}

bool set_display_choice(UiPreferences& p, const std::string& id, int v) {
    if (id == "theme" && v >= 0 && v < hud_theme_count()) p.theme = v;
    else if (id == "ui_scale" && v >= 0 && v <= 15) p.ui_scale = v + 5;
    else return false;
    return true;
}

namespace {
// ALERTS: a warning that can sound, show, or both. Its choices are the ways
// this receiver has (OFF first), each as (beep, screen).
struct Ways { bool beep, screen; };
std::vector<Ways> ways(bool can_beep, bool can_show) {
    std::vector<Ways> w{{false, false}};
    if (can_beep) w.push_back({true, false});
    if (can_show) w.push_back({false, true});
    if (can_beep && can_show) w.push_back({true, true});
    return w;
}
std::vector<std::string> way_names(const std::vector<Ways>& w) {
    std::vector<std::string> out;
    for (const Ways& x : w) out.push_back(!x.beep && !x.screen ? "OFF" : x.beep && x.screen ? "兩者" : x.beep ? "蜂鳴" : "螢幕");
    return out;
}
int way_at(const std::vector<Ways>& w, bool beep, bool screen) {
    for (size_t i = 0; i < w.size(); ++i) if (w[i].beep == beep && w[i].screen == screen) return int(i);
    // A way this receiver has not (a sound with no beeper): what it has of it.
    for (size_t i = 0; i < w.size(); ++i) if ((w[i].beep && beep) || (w[i].screen && screen)) return int(i);
    return 0;
}
bool any_canopy(const HudCaps& caps) {
    for (const auto& s : caps.styles) if (s.canopy) return true;
    return false;
}
std::vector<Ways> craft_ways(const HudCaps& caps, bool beeper) { return ways(beeper, any_canopy(caps)); }
std::vector<Ways> receiver_ways(bool beeper) { return ways(beeper, true); }
std::vector<Ways> recording_ways(bool beeper) { return ways(beeper, true); }
void set_bit(int& bits, int bit, bool on) { bits = on ? bits | bit : bits & ~bit; }

struct BeepRow { const char* id; const char* name; int bit; const char* help; };
// Sounds only (OFF or BEEP), with a beeper.
const BeepRow kBeepRows[] = {
    {"beep_keys", "按鍵音", kBeepKeys, "每次按鍵發出滴聲，配對鍵也一樣。"},
    {"beep_link", "配對音", kBeepPairing, "配對視窗音效：配對中、已配對與失敗。"},
};
}  // namespace

int alerts_choice(const UiPreferences& p, const std::string& id, const HudCaps& caps, bool beeper) {
    if (id == "alert_craft_battery")
        return way_at(craft_ways(caps, beeper), beep_on(p.beeps, kBeepCraftBattery), p.hud_warnings);
    if (id == "alert_receiver_battery")
        return way_at(receiver_ways(beeper), beep_on(p.beeps, kBeepReceiverBattery), p.supply_warning);
    if (id == "alert_recording")
        return way_at(recording_ways(beeper), beep_on(p.beeps, kBeepRecording), p.rec_indicator);
    if (id == "battery") return p.battery;
    if (id == "battery_cells") return p.battery_cells;
    if (id == "voltage_offset") return (p.voltage_offset_mv + 1000) / 50;
    if (id == "link_edge_warning") return p.link_edge_warning;
    for (const BeepRow& r : kBeepRows) if (id == r.id) return beep_on(p.beeps, r.bit) ? 1 : 0;
    return -1;
}

bool set_alerts_choice(UiPreferences& p, const std::string& id, int v, const HudCaps& caps, bool beeper) {
    auto in = [&](int n) { return v >= 0 && v < n; };
    if (id == "alert_craft_battery" || id == "alert_receiver_battery" || id == "alert_recording") {
        const bool craft = id == "alert_craft_battery", rec = id == "alert_recording";
        const auto w = craft ? craft_ways(caps, beeper) : rec ? recording_ways(beeper) : receiver_ways(beeper);
        if (!in(int(w.size()))) return false;
        set_bit(p.beeps, craft ? kBeepCraftBattery : rec ? kBeepRecording : kBeepReceiverBattery, w[size_t(v)].beep);
        (craft ? p.hud_warnings : rec ? p.rec_indicator : p.supply_warning) = w[size_t(v)].screen;
        return true;
    }
    if (id == "battery" && in(2)) p.battery = v;
    else if (id == "battery_cells" && in(7)) p.battery_cells = v;
    else if (id == "voltage_offset" && in(51)) p.voltage_offset_mv = v * 50 - 1000;
    else if (id == "link_edge_warning" && in(2)) p.link_edge_warning = v;
    else {
        for (const BeepRow& r : kBeepRows)
            if (id == r.id && in(2)) { set_bit(p.beeps, r.bit, v != 0); return true; }
        return false;
    }
    return true;
}

std::vector<MenuRow> alerts_rows(const UiPreferences& p, const HudCaps& caps, bool beeper) {
    std::vector<MenuRow> rows;
    auto at = [&](const char* id) { return alerts_choice(p, id, caps, beeper); };
    auto heading = [&](const char* name) {
        MenuRow h; h.id = h.name = name; h.heading = true;
        rows.push_back(h);
    };
    // Each warning under the side it is about: the air unit's (the quad's
    // flight pack, which it runs off), the ground unit's own, and the rest.
    if (const auto w = craft_ways(caps, beeper); w.size() > 1) {
        heading("天空端");
        rows.push_back(choice("alert_craft_battery", "電池", at("alert_craft_battery"), way_names(w),
            "飛行電池低電量與危急時警告，依飛控判定：在 Betaflight 設定警告電壓，讀 OSD 電池警告或 MSP。蜂鳴發出警報；螢幕使面板電壓與 CELL 軌變黃、再變紅閃爍，顯示 LOW BATT 或 LAND NOW。"));
    }
    if (caps.receiver_battery) {
        heading("地面端");
        rows.push_back(choice("alert_receiver_battery", "電池", at("alert_receiver_battery"),
            way_names(receiver_ways(beeper)),
            "眼鏡自身電池低電量（黃）與危急（紅）時警告，依下方電池類型與節數判定。蜂鳴發出警報；螢幕使 HUD 供電變色。"));
        rows.push_back(choice("battery", "電池類型", at("battery"), {"LIPO", "LI-ION"},
            "眼鏡自身電池，供低電量警告：LiPo 每節 3.5V 黃、3.3V 紅；鋰離子 3.3V 黃、3.1V 紅。"));
        rows.push_back(choice("battery_cells", "電池節數", at("battery_cells"), {"AUTO", "1S", "2S", "3S", "4S", "5S", "6S"},
            "眼鏡電池節數。AUTO 依電壓猜測，低電量鋰離子可能誤判（沒電的 4S 讀成健康的 3S）：鋰離子請手動設定。"));
        std::string help = "加到眼鏡供電電壓讀值的偏移，用來對齊電表。";
        if (caps.supply_mv > 0) {
            char h[80];
            std::snprintf(h, sizeof(h), "供電校準偏移（原始 %.2fV -> %.2fV）。", caps.supply_mv / 1000.0f,
                          std::max(0, caps.supply_mv + p.voltage_offset_mv) / 1000.0f);
            help = h;
        }
        rows.push_back(choice("voltage_offset", "電壓偏移", at("voltage_offset"), offsets(caps.supply_mv), help));
    }
    heading("其他");
    if (caps.link_edge_warning)
        rows.push_back(choice("link_edge_warning", "鏈路", at("link_edge_warning"), {"OFF", "螢幕"},
            "鏈路弱時螢幕邊緣變黃，很弱或影像停滯時變紅。"));
    rows.push_back(choice("alert_recording", "錄影", at("alert_recording"), way_names(recording_ways(beeper)),
        "蜂鳴：錄影開始一聲、結束兩聲、無法開始三聲。螢幕：錄影時底部中央小字顯示 REC 與錄影時間。"));
    if (beeper)
        for (const BeepRow& r : kBeepRows) rows.push_back(choice(r.id, r.name, at(r.id), {"OFF", "蜂鳴"}, r.help));
    return rows;
}

std::vector<MenuRow> display_rows(const UiPreferences& p, const DisplayCaps& caps) {
    std::vector<MenuRow> rows;
    std::vector<std::string> themes, scales;
    for (int i = 0; i < hud_theme_count(); ++i) themes.push_back(hud_theme_at(i).name);
    for (int i = 5; i <= 20; ++i) scales.push_back(std::to_string(i / 10) + "." + std::to_string(i % 10) + "x");
    rows.push_back(choice("theme", "主題", display_choice(p, "theme"), std::move(themes), "各色相代表的意義。"));
    rows.push_back(external("bg_video", "背景影像", "未連線時播放待機畫面。"));
    rows.push_back(external("picture_size", "畫面大小", "光學邊緣被裁切時縮小整個畫面。"));
    rows.push_back(choice("ui_scale", "介面縮放", display_choice(p, "ui_scale"), std::move(scales),
        "HUD 字體與選單內容大小，面板位置不變。"));
    if (caps.no_signal) rows.push_back(external("no_signal", "無訊號", "影像停止時螢幕顯示什麼。"));
    MenuRow advanced; advanced.id = advanced.name = "進階"; advanced.heading = true;
    rows.push_back(advanced);
    // Runs over the picture (hud/osd_calibrate.cpp); Screen Mode Auto and Refresh
    // Sync then use what it confirmed.
    if (caps.calibrate_screen)
        rows.push_back(external("calibrate_screen", "螢幕校準",
            "找出此螢幕支援的刷新率，使影像與相機同步。"));
    rows.push_back(external("screen_mode", "螢幕模式", "螢幕解析度與刷新率。"));
    if (caps.refresh_sync) rows.push_back(external("refresh_sync", "刷新同步", "螢幕刷新與相機畫面對齊時機。"));
    if (caps.refresh_sync && caps.sync_margin)
        rows.push_back(external("sync_margin", "同步餘量", "刷新同步延後這麼多刷新。"));
    rows.push_back(external("frame_mode", "幀模式", "畫面從無線電到螢幕的方式。"));
    return rows;
}

std::vector<MenuRow> system_rows(int zone, const SystemCaps& caps, const UiPreferences& p, const HudCaps& hud) {
    std::vector<MenuRow> rows;
    auto heading = [&](const char* name) { MenuRow h; h.id = h.name = name; h.heading = true; rows.push_back(h); };
    auto at = [&](const char* id) { return hud_choice(p, id, hud); };
    rows.push_back(external("wifi", "WiFi 熱點", "眼鏡自身 WiFi 熱點，供手機觀看。"));
    // Only where it keeps logs on the card: that is all it does.
    if (hud.card_logs)
        rows.push_back(choice("debug", "除錯", at("debug"), off_on(),
            "在卡上錄影旁保留日誌：眼鏡、無線電逐幀與天空端飛行日誌。"));
    if (hud.fps_counter)
        rows.push_back(choice("fps_counter", "FPS 計數", at("fps_counter"), off_on(),
            "右上角顯示螢幕幀率與過去一秒最慢幀，選單開啟與否都顯示。"));
    heading("飛行地區");
    rows.push_back(external("licence", "業餘無線電執照",
        "是否持有業餘無線電執照。有執照時，所在 ITU 區域業餘頻段在頻道頁顯示可用；功率依執照。"));
    MenuRow area = external("area", "地區",
        "飛行地區，先選世界區域。設定時鐘與頻道頁允許的頻道。");
    if (caps.web_region) area.help += " 或用手機在眼鏡網頁設定。";
    rows.push_back(area);
    rows.push_back(external("country", "國家", "飛行國家：無線電頻道規則。"));
    if (region_timezone_listed(zone))
        rows.push_back(external("timezone", "時區",
            "時鐘顯示該國哪個時區，頻道規則仍依國家。"));
    heading("時間");
    rows.push_back(external("clock_hour", "小時",
        "設定眼鏡時鐘小時（0-23），立即生效並寫入 RTC。"));
    rows.push_back(external("clock_minute", "分鐘",
        "設定眼鏡時鐘分鐘（0-59），立即生效並寫入 RTC。"));
    // What can only be read, last.
    heading("資訊");
    rows.push_back(external("build", "建置", "此接收程式建置時間。"));
    rows.push_back(external("version", "版本", "接收程式版本與原始碼修訂。"));
    rows.push_back(external("decoder", "解碼器", "硬體影像解碼器。"));
    return rows;
}

std::vector<MenuRow> video_rows(const VideoCaps& caps) {
    std::vector<MenuRow> rows;
    rows.push_back(external("Video Mode", "影像模式", "天空端送出的畫面：尺寸與幀率。"));
    rows.push_back(external("Max Bitrate", "最大位元率",
        "影像位元率上限。AUTO 跟隨鏈路，較低上限畫面較穩、每幀占用空中時間較少。僅 fpvOS 天空端。"));
    if (caps.strips)
        rows.push_back(external("Strips", "分條",
            "每張畫面分條送出，頂部條較早離開天空端編碼器：延遲較低。分條越多延遲越低，但細節較少、接縫較多。OFF 為整張畫面。"));
    if (caps.max_exposure)
        rows.push_back(external("Max Exposure", "最大曝光",
            "相機自動曝光可用最長曝光。較短：動態模糊較少、畫面較新，增益補光，暗處噪點較多。OFF 為相機自身（P1 Air 室內 10ms）。"));
    if (caps.anti_flicker)
        rows.push_back(external("Anti-Flicker", "防閃爍",
            "把相機曝光固定在市電半週期整數倍，避免市電照明閃爍或條紋。選市電頻率（50Hz：歐洲、亞洲多數；60Hz：美洲）。延遲：P1 Air 與 AIO 無，僅縮短曝光；Ascent Lite 室內把短曝光拉長到半週期：60Hz 最多多 4ms、50Hz 多 5ms，動態模糊較多。亮光或最大曝光低於 10ms（50Hz）/8ms（60Hz）時無效。"));
    for (const auto& [id, name] : {std::pair<const char*, const char*>{"Rotate", "旋轉"}, {"Scene", "場景"},
                                   {"EV", "EV"}, {"White Balance", "白平衡"}, {"Saturation", "飽和度"},
                                   {"Contrast", "對比"}, {"Sharpness", "銳利度"}, {"3D DNR", "3D DNR"},
                                   {"Focus Mode", "對焦模式"}})
        if (caps.scene || std::string(id) != "Scene")
            rows.push_back(external(id, name, "變更天空端相機設定。"));
    return rows;
}

std::vector<MenuRow> radio_rows(const RadioCaps& caps) {
    std::vector<MenuRow> rows;
    if (caps.analog)
        rows.push_back(external("analog", "類比接收",
            "把眼鏡變成類比 5.8GHz 接收機（AnalogAscention）。在其選單回 HD 或重開機即返回，除非啟動設定為 REMEMBER。不變更無線電韌體：類比版在 RAM 執行。"));
    const MenuRow firmware = external("radio_firmware", "眼鏡無線電韌體", caps.firmware_switch
        ? "眼鏡自身無線電韌體：STOCK，或已安裝的 OPEN8030（開源）。不變更天空端。按 Enter 套用：無線電重啟，約 10 秒畫面回來。"
        : "眼鏡自身的無線電韌體，不變更天空端。");
    if (!caps.linked) {
        // Binding is how an air unit becomes associated in the first place;
        // a firmware that does not link is the time to switch.
        rows.push_back(external("bind", "配對",
            "眼鏡與天空端配對。先讓天空端進配對模式：長按配對鍵直到 LED 變紅。"));
        rows.push_back(firmware);
        return rows;
    }
    if (caps.channel)
        rows.push_back(external("channel", "頻道",
            "鏈路所在頻道、各頻道占用與國家允許範圍。設定系統時區後，AUTO 在連線時選最安靜的允許頻道。"));
    if (caps.channel)
        rows.push_back(external("channel_hop", "頻道跳轉",
            "ON：天空端在國家允許頻道自行跳轉（系統時區）。在無線電頻道選頻道會關閉它。"));
    if (caps.power) {
        rows.push_back(external("power_mode", "功率模式",
            "FIXED 固定發射功率。AUTO 讓鏈路向天空端要求所需功率，上限為該等級。"));
        rows.push_back(external("power", "發射功率",
            "無線電輸出。越大距離越遠、越熱。AUTO 時為可用上限，天空端要求不超過此值。"));
    }
    if (caps.max_mcs)
        rows.push_back(external("max_mcs", "最大 MCS", "Open8030 允許的最高接收 MCS。"));
    if (caps.max_bw)
        rows.push_back(external("max_bw", "最大頻寬", caps.open8030
            ? "影像鏈路可多寬；低於上限時鏈路依訊號選寬度。強訊號 40：位元率較高、無線電幀較短、距離較短。較窄距離較遠。按 Enter 套用，不重啟。"
            : "影像鏈路可多寬。強訊號 40 會升寬：位元率較高、無線電幀較短、距離較短。20 距離較遠。按 Enter 套用：無線電重啟，約 10 秒畫面回來。"));
    rows.push_back(firmware);
    if (caps.link_profile)
        rows.push_back(external("link_profile", "鏈路模式",
            "低延遲在最初錯誤幀就降速：延遲穩定，室內畫面較軟。品質跟隨訊號並以重送修復遺失：畫面最好，延遲變化較大。平衡為預設：同品質，40MHz 最多 MCS 8。立即套用，不重啟。"));
    rows.push_back(external("standby", "自動待機", "暫時強制開啟或關閉天空端低功率待機。"));
    return rows;
}

std::vector<MenuRow> dvr_rows(const DvrCaps& caps, const UiPreferences& p) {
    std::vector<MenuRow> rows;
    MenuRow source = external("dvr_source", "來源", caps.screen_source
        ? "REC 錄製內容：圖傳串流或整個畫面。"
        : "錄製天空端送出的 FPV 串流：完整品質，無 HUD。");
    source.editable = caps.screen_source;
    rows.push_back(source);
    if (caps.record)
        rows.push_back(external("record", "錄影", "開始或停止錄影；REC 鍵相同。"));
    rows.push_back(choice("rec_on_arm", "解鎖自動錄影", p.rec_on_arm ? 1 : 0, off_on(),
        "飛行器解鎖時開始錄影，上鎖後 3 秒停止（期間再解鎖則繼續）。用 REC 手動開始或停止的錄影不受影響。"));
    rows.push_back(external("dvr_audio_record", "錄音",
        "錄影時同時錄天空端聲音（原廠天空端或 fpvOS 音頻天空端，Lite+ 有麥克風）；下次錄影生效。"));
    if (caps.gallery)
        rows.push_back(external("gallery", "相簿", "瀏覽與播放錄影檔。"));
    rows.push_back(external("folder", "資料夾", "錄影檔寫入位置。"));
    rows.push_back(external("space", "剩餘空間", "錄影分區剩餘空間。"));
    rows.push_back(caps.whole_card
        ? external("format_card", "格式化 SD 卡", "清除整張 SD 卡並做成單一 exFAT 錄影分區，保留設定與配對。按 Enter，5 秒內再按 Enter。")
        : external("format_card", "格式化錄影區",
              "清除錄影分區並重新格式化（exFAT），不動卡上系統、設定與配對。按 Enter，5 秒內再按 Enter。完成後眼鏡重啟。"));
    return rows;
}

} // namespace kestrel_ui
