#pragma once
// The idle and lock screens as every receiver shows them: what they say and
// when. Each engine draws them its own way - the VRX Pro's in hud/hud_idle.cpp,
// hud/hud_lock.cpp and hud/hud_strip.cpp, the AR9311s' in ui_lvgl/idle_scene.cpp
// and ui_lvgl/view.cpp (draw_status) - from these.
#include "system/gnd/radio.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>

namespace kestrel_ui {

// The idle screen's word under the wordmark: "HD" in the text colour, "就緒"
// in the accent.
struct IdleReady { const char* lead; const char* word; };
inline IdleReady idle_ready() { return {"HD", "就緒"}; }

inline const char* lock_heading() { return "取得影像中"; }
// The lock screen's second line: which stage the link is actually in. A stall
// is worth seeing - stuck on SEARCHING and stuck on WAITING FOR KEYFRAME are
// different problems. linked: the radio's link is up; mhz its channel (0: not
// known); asked: the video stream has been asked of the air unit (where the
// receiver cannot tell, true); telemetry: the flight controller's arrives
// (fresh, 3 s).
inline std::string lock_stage(bool linked, int mhz, bool asked, bool telemetry) {
    if (!linked && !telemetry) return "搜尋中";
    if (linked && !asked) return mhz > 0 ? "LINK " + std::to_string(mhz) + " MHz" : std::string("已連線");
    if (!telemetry) return "握手中";
    return "等待關鍵幀";
}

// The pairing window (gnd::BindState) in words: a headline and the line under
// it; both empty when there is none. Shown whatever else is up: its results
// (BOUND, ALREADY LINKED) come with a link.
struct BindText { std::string head, sub; };
inline BindText bind_text(int state, int secs_left, unsigned peer) {
    char b[48];
    switch (state) {
    case gnd::BIND_RUNNING:
        std::snprintf(b, sizeof b, "配對中   %d 秒", secs_left);
        return {b, "按天空端配對鍵  -  再按配對取消"};
    case gnd::BIND_OK:
        std::snprintf(b, sizeof b, "%02X:%02X:%02X:%02X   已保存", (peer >> 24) & 0xFF, (peer >> 16) & 0xFF,
                      (peer >> 8) & 0xFF, peer & 0xFF);
        return {"已配對", b};
    // Not a failure: the radio started hearing an air unit, so the window had
    // nothing left to look for.
    case gnd::BIND_LINKED: return {"已連線", "天空端已連接"};
    case gnd::BIND_FAILED: return {"找不到天空端", "按天空端配對鍵"};
    default: return {};
    }
}

// The clock: 24-hour pads the hour ("09:11"), 12-hour does not ("9:11 AM") -
// the convention each is read with.
inline std::string clock_text(const std::tm& t, bool h24) {
    char b[16];
    if (h24) std::snprintf(b, sizeof b, "%02d:%02d", t.tm_hour, t.tm_min);
    else std::snprintf(b, sizeof b, "%d:%02d %s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min, t.tm_hour < 12 ? "AM" : "PM");
    return b;
}

} // namespace kestrel_ui
