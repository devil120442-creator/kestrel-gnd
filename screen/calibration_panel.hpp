#pragma once
// DISPLAY > Calibrate Screen's panel in the middle of the screen, the same on
// every receiver: its intro, each step and FOLLOW's, the result, and the list
// of modes with how each went, kept one size from the intro to the result.
// The VRX Pro's HUD (hud/osd_calibrate.cpp, hud/osd_prompt.cpp) and the
// AR9311s' (app/ascent_main.cpp) both show it; the run itself is
// display/calibration.hpp.
#include <string>
#include <vector>

#include "display/calibration.hpp"
#include "screen/refresh_sync_menu.hpp"   // sync_text
#include "ui/prompt.hpp"

namespace screen {

constexpr int kCalPanelLines = 3;

// The steps on the panel: each mode and FOLLOW, and how it went.
inline std::vector<kestrel_ui::PromptItem> cal_items(const display::CalibrationRun& run) {
    using R = display::CalibrationRun::Result;
    using T = kestrel_ui::PromptItem;
    std::vector<T> v;
    for (const auto& it : run.items())
        switch (it.result) {
        case R::Now: v.push_back({it.label, "測試中", T::Now}); break;
        case R::Pass: v.push_back({it.label, "通過", T::Good}); break;
        case R::Fail: v.push_back({it.label, "失敗", T::Bad}); break;
        case R::Skipped: v.push_back({it.label, "已跳過", T::Quiet}); break;
        default: v.push_back({it.label, "", T::Waiting}); break;
        }
    return v;
}

inline kestrel_ui::Prompt cal_panel(std::string title, std::vector<std::string> lines,
                                    std::vector<kestrel_ui::PromptKey> keys, const display::CalibrationRun* run = nullptr) {
    kestrel_ui::Prompt p;
    p.title = std::move(title);
    p.lines = std::move(lines);
    p.keys = std::move(keys);
    p.min_lines = kCalPanelLines;
    if (run) p.items = cal_items(*run);
    return p;
}

inline std::string cal_upper(std::string s) {
    for (char& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

// Before it runs: what it does and the modes it will try. reason: why it is
// offered ("New screen"; "" from the menu). left_s >= 0: it closes by itself
// in that many seconds.
inline kestrel_ui::Prompt cal_intro(const display::CalibrationRun* run, const std::string& reason, int left_s) {
    kestrel_ui::Prompt p = cal_panel(reason.empty() ? "螢幕校準" : "螢幕校準  -  " + cal_upper(reason),
                                     {"以下每個模式依序試，伴隨嗶聲。",
                                      "切換時螢幕可能黑屏幾秒。",
                                      "之後：畫面穩定按 ENTER，不穩定按 BACK，方向鍵停止。"},
                                     {{"ENTER", "開始"}, {"BACK", "現在不要"}}, run);
    if (left_s >= 0) {
        p.countdown = sync_text("%d s", left_s);
        p.footer = "之後會自行關閉";
    } else {
        p.footer = "未回答視為否";
    }
    return p;
}

// A mode on trial, left_s to answer.
inline kestrel_ui::Prompt cal_step(const display::CalibrationRun& run, int left_s) {
    kestrel_ui::Prompt p = cal_panel(sync_text("螢幕校準  -  測試 %zu / %zu", run.index() + 1, run.count()),
                                     {"畫面穩定嗎？", "螢幕顯示新模式可能需要幾秒。"},
                                     {{"ENTER", "是"}, {"BACK", "否"}, {"ARROW", "停止"}}, &run);
    p.countdown = sync_text("%d s", left_s);
    p.footer = "未回答視為否";
    return p;
}

// Refresh Sync FOLLOW on trial: first the screen's own mode held (on false),
// then FOLLOW moving it. What moves: the VRX Pro its frames - to the camera,
// or made-up pictures at sim_fps (0: the camera's); clock (the AR9311s) the
// screen's pixel clock, as FOLLOW does. ready: watched long enough to be
// answered.
inline kestrel_ui::Prompt cal_follow(const display::CalibrationRun& run, bool on, int sim_fps, bool ready, int left_s,
                                     bool clock = false) {
    std::vector<std::string> lines;
    if (!on)
        lines = {"先用螢幕自身模式穩定顯示，讓它鎖定。",
                 clock ? "之後刷新同步 FOLLOW 開始移動其時鐘。" : "之後刷新同步 FOLLOW 開始移動其幀。"};
    else
        lines = {clock ? std::string("FOLLOW 現在移動螢幕時鐘，如同對相機一樣。")
                 : sim_fps ? sync_text("刷新同步 FOLLOW 現在把螢幕對齊到模擬的 %d fps 影像。", sim_fps)
                           : std::string("刷新同步 FOLLOW 現在把螢幕對齊到相機。"),
                 "畫面保持穩定、無閃爍、無黑幀嗎？"};
    kestrel_ui::Prompt p = cal_panel("螢幕校準  -  刷新同步 FOLLOW", std::move(lines), {}, &run);
    if (!on || !ready) {
        p.keys = {{"ARROW", "停止"}};
        p.countdown = "準備中...";
    } else {
        p.keys = {{"ENTER", "穩定"}, {"BACK", "閃爍"}, {"ARROW", "停止"}};
        p.countdown = sync_text("%d s", left_s);
        p.footer = "未回答視為閃爍";
    }
    return p;
}

// Done and saved: how many modes were shown, and what the screen is set to.
inline kestrel_ui::Prompt cal_done(const display::CalibrationRun* run, size_t seen, size_t all,
                                   std::vector<std::string> then) {
    std::vector<std::string> lines = {sync_text("%zu / %zu 個模式有顯示。", seen, all)};
    for (std::string& l : then) lines.push_back(std::move(l));
    return cal_panel("螢幕已校準", std::move(lines), {{"ENTER", "關閉"}}, run);
}

// Stopped (an arrow, M): nothing saved.
inline kestrel_ui::Prompt cal_stopped(const display::CalibrationRun* run) {
    return cal_panel("校準已停止", {"未保存：螢幕恢復原狀。"}, {{"ENTER", "關閉"}}, run);
}

// Where it cannot run, why.
inline kestrel_ui::Prompt cal_not_possible(const std::string& why) {
    return cal_panel("螢幕校準", {"此處無法進行。", why}, {{"ENTER", "關閉"}});
}

}  // namespace screen
