#pragma once
// The air unit as a whole: what it is and runs, its state, its standby mode,
// its flight logs.
#include <vector>
#include <cstdint>
#include <cstring>
#include <string>

#include "system/part.hpp"

namespace air {

// What the air unit says it is and runs (AIR UNIT > INFO): from its version
// message (cmd 0x04, stock and kestrel-air) and kestrel-air's info message
// (0x50, "key=value" lines). Emptied when the link goes, so it is always
// the unit on the other end.
struct Info {
    bool version = false;       // a version message came
    bool kestrel = false;       // ... saying kestrel-air
    int  stock[3] = {0, 0, 0};  // the stock firmware's APP_VERSION, both apps
    int  hw = -1;               // board-ID version byte (0x10..0x13)
    uint32_t chipid = 0;        // bytes 1..4 from the stock app (it sends 0); the tag from kestrel-air
    int  rf_hw = -1;            // the RF board's version, TLV 0x14 of cmd 0x03
    int  proto = 0;             // kestrel-air's protocol and feature bits
    uint8_t feat = 0;
    // What it has beyond those bits, as it shows it: kAirFeat864p144
    // (its info), kAirSaidFrameClock, kAirSaidSensorTiming.
    uint32_t said = 0;
    // kestrel-air's info (0x50): its "key=value" lines, as many as fit (keys
    // to 15 characters, values to 63).
    static constexpr int kMaxKv = 24;
    struct Kv { char key[16]; char value[64]; };
    int kv_n = 0;
    Kv kv[kMaxKv] = {};
    // What it has on, by name (Radio Clock, Frame Clock...): its feature bits
    // and what it said, as the radio names them.
    static constexpr int kMaxCaps = 18;
    int caps_n = 0;
    char caps[kMaxCaps][24] = {};
    std::string get(const char *k) const {
        for (int i = 0; i < kv_n; i++) if (strcmp(kv[i].key, k) == 0) return kv[i].value;
        return std::string();
    }
};

// The camera settings it applies (VIDEO tab rows), bit n for the tab's row n
// (OSD video_row: 1 Rotate .. 9 Focus Mode), by its info's cam_ctrl names
// (cam= from older kestrel-air); all of them when the info does not say
// (stock, the Lite). White Balance has two more bits for its values: wb, the
// kelvin presets; wb_lock, Lock current (-1 on the wire) - only where said.
enum CamSetting : uint16_t {
    kCamRotate = 1 << 1, kCamScene = 1 << 2, kCamEv = 1 << 3, kCamWb = 1 << 4,
    kCamSat = 1 << 5, kCamContrast = 1 << 6, kCamSharpness = 1 << 7, kCamDnr3d = 1 << 8,
    kCamFocus = 1 << 9, kCamWbKelvin = 1 << 10, kCamWbLock = 1 << 11, kCamAll = 0xffff,
};
// White Balance's values an air unit takes: the kelvin presets, Lock current.
inline bool cam_wb_kelvin(uint16_t cam) { return cam == kCamAll || (cam & kCamWbKelvin); }
inline bool cam_wb_lock(uint16_t cam) { return cam != kCamAll && (cam & kCamWbLock); }
inline uint16_t cam_settings_of(const std::string &list) {
    static const struct { const char *name; uint16_t bit; } names[] = {
        {"rotate", kCamRotate}, {"scene", kCamScene}, {"ev", kCamEv},
        {"wb", kCamWb | kCamWbKelvin}, {"wb_lock", kCamWb | kCamWbLock},
        {"sat", kCamSat}, {"contrast", kCamContrast}, {"sharpness", kCamSharpness},
        {"3dnr", kCamDnr3d}, {"focus", kCamFocus},
    };
    uint16_t m = 0;
    for (size_t p = 0; p <= list.size();) {
        size_t c = list.find(',', p);
        if (c == std::string::npos) c = list.size();
        const std::string n = list.substr(p, c - p);
        for (const auto &e : names) if (n == e.name) m |= e.bit;
        p = c + 1;
    }
    return m;
}

// The feature bit (= Ar8030Link::kAirFeat4x3) of an air unit whose info lists
// 4:3 live views (4x3=): VIDEO > Aspect Ratio is listed, and the modes that need
// it are the 4:3 ones.
static const uint32_t kFeat4x3 = 0x10000;

// Whether the Video Mode list's mode i, which takes the feature bits `need`
// (sky::VideoMode), is one the air unit runs: one its info lists where it lists
// them (UnitState::modes_said, video_modes; the 4:3 ones always), else one its
// features give - stock and any air unit those needing none, kestrel-air those
// its bits say.
inline bool video_mode_offered(bool modes_said, uint32_t modes, uint32_t features, int i, uint32_t need) {
    if (modes_said || (need & kFeat4x3)) return i >= 0 && i < 32 && (modes >> i & 1);
    return (need & ~features) == 0;
}

// A mode of the radio's table (sky::menu_modes) as a menu takes it, at its index
// there: its name, the feature bits it takes (0: any air unit), its real rate
// and the size Video Mode names it by ("1080p").
struct VideoMode {
    std::string name;
    uint32_t need = 0;
    int fps = 0;
    std::string size;
    bool is_4x3() const { return need & kFeat4x3; }
};
// The menu names a size and a shape, not a rate: Video Mode's sizes, largest
// first, and Aspect Ratio.
static const char* const kVideoSizes[] = {"1080p", "864p", "720p"};
// The mode a size stands for: the fastest `offered` one of that size and shape,
// up to 120 fps (864p144 shows less of the camera's width: 80% for 97%). -1: none.
template <class Offered>
int mode_for_size(const std::vector<VideoMode>& list, const std::string& size, bool four_three, Offered offered) {
    int best = -1;
    for (int i = 0; i < (int)list.size(); i++)
        if (list[i].size == size && list[i].is_4x3() == four_three && list[i].fps <= 120 && offered(i) &&
            (best < 0 || list[i].fps > list[best].fps)) best = i;
    return best;
}
// The size's 50 fps mode, listed beside its fastest: for a 100 Hz screen, which
// shows each of its pictures twice. -1: none.
template <class Offered>
int mode_50_for_size(const std::vector<VideoMode>& list, const std::string& size, bool four_three, Offered offered) {
    for (int i = 0; i < (int)list.size(); i++)
        if (list[i].size == size && list[i].is_4x3() == four_three && list[i].fps == 50 && offered(i)) return i;
    return -1;
}
// The mode for the other shape: of the same size where the air unit has it, else
// the largest it has. -1: none.
template <class Offered>
int mode_for_aspect(const std::vector<VideoMode>& list, bool four_three, const std::string& size, Offered offered) {
    int m = mode_for_size(list, size, four_three, offered);
    for (const char* s : kVideoSizes) if (m < 0) m = mode_for_size(list, s, four_three, offered);
    return m;
}

struct UnitState {
    Info info;
    uint32_t features = 0;     // kestrel-air's feature bits and its info's (0: none or stock)
    uint16_t cam_settings = kCamAll;   // the camera rows it applies (CamSetting)
    // The Video Mode list's modes it runs, bit i for the list's mode i
    // (sky::kFpvModes), where its info lists them (modes=, the P1 Air).
    // Where it does not, the modes its features give (video_mode_offered). The
    // 4:3 ones its info lists (4x3=) are always here.
    bool modes_said = false;
    uint32_t video_modes = 0;
    // Each list mode's field of view, where its info says it (fov=): the
    // share of its sensor's width the picture shows, percent; 0 not said.
    uint8_t mode_fov[32] = {};
    bool stock = false;        // the stock air app
    bool max_bw = false;       // takes the goggle's bandwidth cap
    bool low_power = false;    // drawing standby power (cmd 0x05 bytes 29-30)
    bool vtx_temp_valid = false;
    bool vtx_camera_hot = false; // its camera off for heat (cmd 0x05 byte 29 bit 3)
    float vtx_cpu_c = 0;       // its SoC, cmd 0x05 byte 1
    uint64_t handshake_sent_us = 0;   // the last air handshake sent (0: none)
    // Its standby mode (TLV 0x12) as it reports it, with how many times it has:
    // whether it goes to standby disarmed.
    uint32_t standby_n = 0;
    bool standby = false;
};

class Unit : public Part<UnitState> {
public:
    virtual Ticket set_standby(bool on) = 0;   // AIR UNIT > Standby
    virtual Ticket set_logs(bool on) = 0;      // its flight logs (kestrel-air): HUD > Debug
};

}  // namespace air
