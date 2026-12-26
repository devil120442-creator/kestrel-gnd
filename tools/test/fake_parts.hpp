#pragma once
// The receiver's parts (system/) as plain fakes, for the UI's tools with no
// radio (tools/test/hud_shot.cpp, ui_lvgl/ui_shot.cpp): each holds the state
// it is given and wakes its watcher, and numbers what it is asked without
// carrying it out. All on one thread.
#include <cstring>

#include "base/bus.hpp"
#include "system/air/camera.hpp"
#include "system/air/encoder.hpp"
#include "system/air/fc.hpp"
#include "system/air/power.hpp"
#include "system/air/radio.hpp"
#include "system/air/unit.hpp"
#include "system/gnd/radio.hpp"
#include "system/gnd/timing.hpp"

#include <deque>
#include <utility>

namespace fake_parts {

inline uint32_t g_seq = 0;
inline Ticket ask(int value) { return Ticket{++g_seq, value}; }

template <class I> class Fake : public I {
public:
    using S = decltype(std::declval<const I&>().state());
    S s{};
    S state() const override { return s; }
    uint32_t version() const override { return v_; }
    void watch(bus::Waker* w) override { w_ = w; }
    void publish() { v_++; if (w_) w_->poke(); }
protected:
    uint32_t v_ = 0;
    bus::Waker* w_ = nullptr;
};
// The UI simulator's P1 Air in 720p100 (sim::Scene::p1_fov), or not: its
// modes and fields of view by sky::kFpvModes' indices (720p90 2, 720p100 3,
// 1080p60 7) - the same on both engines' tools.
inline void sim_p1_fov(air::CameraState& c, air::UnitState& u, bool on) {
    u.modes_said = on;
    u.video_modes = on ? (1u << 2 | 1u << 3 | 1u << 7) : 0;
    std::memset(u.mode_fov, 0, sizeof(u.mode_fov));
    if (on) { u.mode_fov[2] = 67; u.mode_fov[3] = 67; u.mode_fov[7] = 100; }
    c.mode_n = on ? 1 : 0;
    c.video_mode = on ? 3 : -1;
}
// An Ascent Lite+ as kestrel-air says it (its feature bits, its info's 4x3=
// and fov=), in the mode of sky::kFpvModes' index `mode` (-1: no such unit):
// 1080p50 6, 1080p120 9, or in 4:3 1056p120 17 (720p120 is 13, 864p120 14,
// 1056p100 16).
inline void sim_lite_plus(air::CameraState& c, air::UnitState& u, int mode) {
    const bool on = mode >= 0;
    u.features = on ? air::kFeat4x3 | 0x60140 : 0;
    u.modes_said = false;
    u.video_modes = on ? 1u << 13 | 1u << 14 | 1u << 16 | 1u << 17 : 0;
    const uint8_t fov[] = {100, 100, 0, 100, 97, 80, 100, 100, 100, 97, 0, 0, 0, 73, 73, 0, 73, 73};
    std::memset(u.mode_fov, 0, sizeof(u.mode_fov));
    if (on) std::memcpy(u.mode_fov, fov, sizeof(fov));
    c.mode_n = on ? 1 : 0;
    c.video_mode = mode;
}
// Its GT Pro 4W (sim::Scene::gt_pro_mw), sending at the level's top; 0: no
// project number, as the other scenes.
inline void sim_gt_pro(air::RadioState& r, int mw) {
    r.prj = mw ? AR_AIR_GT_PRO : 0;
    r.fine = mw ? 1 : 0;
    r.tx_power_mw = r.tx_power_want_mw = mw;
    r.live_dbm = mw ? ar_air_dbm_from_mw(ar_pwr_top(mw)) : 0;
}
struct FakeCamera : Fake<air::Camera> {
    Ticket set(air::CameraField, int v) override { return ask(v); }
    Ticket set_mode(int i) override { return ask(i); }
};
struct FakeEncoder : Fake<air::Encoder> {
    Ticket set_max_bitrate(int kbps) override { return ask(kbps); }
    Ticket set_max_exposure(int us) override { return ask(us); }
    Ticket set_antiflicker(int hz) override { return ask(hz); }
    Ticket set_strips(int n) override { return ask(n); }
};
struct FakeAirRadio : Fake<air::Radio> {
    Ticket set_tx_power(int mw) override { return ask(mw); }
    bool take_resend(air::Resend&) override { return false; }
    uint64_t resends_dropped() const override { return 0; }
};
struct FakeUnit : Fake<air::Unit> {
    Ticket set_standby(bool on) override { return ask(on); }
    Ticket set_logs(bool on) override { return ask(on); }
};
struct FakeFc : air::Fc {
    std::deque<air::FcChunk> q;
    bus::Waker* w = nullptr;
    bool take(air::FcChunk& c) override {
        if (q.empty()) return false;
        c = q.front();
        q.pop_front();
        return true;
    }
    bool pending() const override { return !q.empty(); }
    uint64_t dropped() const override { return 0; }
    void watch(bus::Waker* x) override { w = x; }
    void push(const air::FcChunk& c) {
        const bool was_empty = q.empty();
        q.push_back(c);
        if (was_empty && w) w->poke();
    }
};
struct FakeRadio : Fake<gnd::Radio> {
    std::deque<gnd::ScanSample> scans;
    std::deque<float> rates;
    Ticket set_firmware(int firmware) override { return ask(firmware); }
    Ticket set_link_profile(int profile) override { return ask(profile); }
    Ticket set_frame(int mode) override { return ask(mode); }
    Ticket set_max_mcs(int mcs) override { return ask(mcs); }
    Ticket set_max_bandwidth(int mhz) override { return ask(mhz); }
    Ticket set_steady(bool on) override { return ask(on); }
    Ticket set_channel(int) override { return ask(0); }
    Ticket set_channel_auto(bool hop) override { return ask(hop); }
    void search_channels() override {}
    void scan_screen(bool) override {}
    void bind() override {}
    void region_changed() override {}
    bool take_scan(gnd::ScanSample& sc) override { return take(scans, sc); }
    bool take_rate(float& mbps) override { return take(rates, mbps); }
    uint64_t dropped() const override { return 0; }
    void scan(const gnd::ScanSample& sc) { scans.push_back(sc); if (w_) w_->poke(); }
    void rate(float mbps) { rates.push_back(mbps); if (w_) w_->poke(); }
private:
    template <class T> static bool take(std::deque<T>& q, T& out) {
        if (q.empty()) return false;
        out = q.front();
        q.pop_front();
        return true;
    }
};
struct FakeTiming : Fake<gnd::Timing> {};

// A channel scan as the radio sends them while linked (the sims push one each
// half second): eight channels from 5740 MHz, the link's among them, each one
// AUTO may take, at the noise of a quiet band.
inline gnd::ScanSample sim_scan(uint64_t now_ms, int link_mhz) {
    gnd::ScanSample sc;
    sc.chan_num = 8;
    for (int i = 0; i < sc.chan_num; i++) {
        sc.freq_mhz[i] = 5740 + 20 * i;
        sc.power_dbm[i] = -95 + 7 * (i % 4);
        sc.usable[i] = 1;
        if (sc.freq_mhz[i] == link_mhz) sc.acs_chan = sc.work_chan = i;
    }
    sc.last_update_ms = now_ms ? now_ms : 1;
    return sc;
}

}  // namespace fake_parts
