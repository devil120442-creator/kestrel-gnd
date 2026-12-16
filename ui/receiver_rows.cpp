#include "ui/receiver_rows.hpp"
#include "base/no_signal.hpp"

#include <cstdio>

namespace kestrel_ui {
namespace {
ReceiverControl& fresh(BackendState& b, const char* id) {
    ReceiverControl& c = b.controls[id];
    c = {};
    c.known = c.enabled = true;
    return c;
}
}  // namespace

void trick_controls(BackendState& b, int mode, int best) {
    ReceiverControl& c = fresh(b, "trick_mode");
    c.value = mode;
    c.live = true;
    c.choices = {{1, "AUTO"}, {2, "ON"}, {0, "OFF"}};
    for (const auto& x : c.choices) if (x.value == mode) c.text = x.label;
    c.help = "翻滾、橫滾、旋轉與筋斗，讀相機 IMU 計分顯示於畫面：2.5 秒內的動作組成連招。上鎖顯示本趟分數。AUTO 僅解鎖時計分；ON 未解鎖也計分，供桌面測試（放下 5 秒結束本趟）。";
    if (best > 0) c.help += " 最佳本趟：" + std::to_string(best) + "。";
    ReceiverControl& lib = fresh(b, "trick_library");
    lib.action = true;
    lib.hint = lib.text = "OK：開啟";
}

void no_signal_control(BackendState& b, int value) {
    auto& c = b.controls["no_signal"];
    c = {};
    c.known = c.enabled = c.live = true;
    c.value = value;
    c.choices = {{base::kNoSignalIdle, "IDLE SCREEN"}, {base::kNoSignalLast, "LAST PICTURE"}};
    c.choice_help = {"While no picture comes: back to the idle screen after 1.5 s, and into the picture again "
                     "with the first one.",
                     "While no picture comes: the last picture stays on the screen."};
    for (const auto& x : c.choices) if (x.value == value) c.text = x.label;
}

void dvr_source_control(BackendState& b, bool screen_source, bool screen) {
    static const char* const kFpv = "錄製天空端送出的 FPV 串流：完整品質，無 HUD。\n不影響 FPV 畫面延遲。";
    ReceiverControl& c = fresh(b, "dvr_source");
    if (!screen_source) {
        c.text = "FPV";
        c.help = kFpv;
        return;
    }
    c.value = screen ? 1 : 0;
    c.choices = {{0, "FPV"}, {1, "螢幕"}};
    c.text = c.choices[size_t(c.value)].label;
    c.choice_help = {kFpv, "錄製螢幕畫面與 HUD，如你所見，每秒 60 次。\n錄影時 FPV 畫面延遲約多 1ms。"};
}

std::string storage_text(int64_t bytes) {
    if (bytes < 0) return "--";
    char t[32];
    const double gb = double(bytes) / 1073741824.0;
    if (gb >= 10.0) std::snprintf(t, sizeof(t), "%.0f GB", gb);
    else if (gb >= 1.0) std::snprintf(t, sizeof(t), "%.1f GB", gb);
    else std::snprintf(t, sizeof(t), "%.0f MB", gb * 1024.0);
    return t;
}

void dvr_storage_controls(BackendState& b, const std::string& folder, int64_t free_bytes, const std::string& why_not) {
    fresh(b, "folder").text = folder;
    ReceiverControl& space = fresh(b, "space");
    space.text = storage_text(free_bytes);
    space.reason = why_not;
}
}  // namespace kestrel_ui
