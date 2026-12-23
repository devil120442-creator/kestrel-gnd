#include "ui/receiver_controls.hpp"
#include "system/air/camera.hpp"
#include "system/air/encoder.hpp"
#include "system/air/power.hpp"
#include "system/air/bandwidth.hpp"
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace kestrel_ui {
void ReceiverControls::update(BackendState& state, uint64_t now) {
    const auto g = ground_.state();
    const bool linked = g.link.active && g.link.state == gnd::kLinkUp &&
        g.link.last_update_ms && now / 1000 >= g.link.last_update_ms && now / 1000 - g.link.last_update_ms < 6000;
    const auto unit = unit_.state();
    auto& details = state.link;
    details.distance_m = linked ? g.dist_m : -1;
    details.bandwidth_step = linked ? g.link.bw_step : -1;
    details.air_power_mw = linked ? g.link.air_pwr_mw : 0;
    details.air_live_dbm = linked ? air_.state().live_dbm : 0;
    details.gnd_live_dbm = g.live_dbm;   // as the VRX Pro: whenever the radio has said it
    details.video_mbps = linked ? g.video_mbps : 0;
    details.link_mbps = linked ? g.link.rx_data_rate_kbps / 1000.0f : 0;
    details.standby = linked && unit.low_power;
    details.radio_valid = linked;
    details.snr_db = linked ? g.link.snr : 0;
    details.fec_error = linked ? g.link.fec_error : 0;
    details.gains_cur = linked ? g.link.gains_cur : 0;
    details.gains_max = linked ? g.link.gains_max : 0;
    details.vtx_temperature_valid = linked && unit.vtx_temp_valid;
    details.vtx_temperature_c = unit.vtx_cpu_c;
    details.vtx_camera_hot = linked && unit.vtx_camera_hot;
    details.vtx_fpvos = linked && unit.info.kestrel;
    if (linked) {
        auto& h = details.held;
        h.bw_step = details.bandwidth_step; h.air_power_mw = details.air_power_mw;
        h.air_live_dbm = details.air_live_dbm; h.standby = details.standby;
        h.temperature_valid = details.vtx_temperature_valid; h.temperature_c = details.vtx_temperature_c;
    }
    const std::array<uint32_t,5> versions{camera_.version(),encoder_.version(),air_.version(),unit_.version(),ground_.version()};
    if (initialized_ && versions == versions_ && linked == connected_ && state.service.connected == service_connected_) return;
    service_connected_ = state.service.connected;
    initialized_ = true; versions_ = versions; connected_ = linked;
    const auto c = camera_.state(); const auto e = encoder_.state();
    const auto a = air_.state(); const auto u = unit_.state();
    const bool p1 = u.info.get("model").find("P1 Air") != std::string::npos;
    controls_.clear();
    auto choice = [&](const char* id, int value, bool known, bool supported,
                      std::vector<ReceiverChoice> choices, const char* why = "") {
        auto& control = controls_[id];
        control.value = value; control.known = linked && known;
        control.enabled = linked && known && supported;
        control.choices = std::move(choices);
        control.reason = !linked ? "Connect an air unit." : !supported ? why : !known ? "Waiting for the air unit's settings." : "";
    };
    // Values and labels match VRX Pro's on-wire domains. The camera rows the air
    // unit applies, as the VRX Pro's menu has them (UnitState::cam_settings):
    // those its info lists (cam_ctrl=: the Lites all of them, with White Balance's
    // Lock current; the P1 EV, White Balance Auto with Lock current and the
    // kelvin presets, Rotate, Saturation, Contrast, Sharpness, 3D DNR), all but
    // Lock current where it lists none (stock, an older kestrel-air). A kestrel-air
    // has said once its info came; a P1 that lists none applies none (its
    // settings echo back all the same: no proof the sensor has them).
    const char* cam_reason = "Not on this air unit: its camera has no such setting.";
    const bool cam_said = u.stock || (u.info.kestrel && !u.info.get("model").empty());
    const bool cam_listed = !u.info.get("cam_ctrl").empty() || !u.info.get("cam").empty();
    const uint16_t cam = !cam_said || (p1 && !cam_listed) ? 0 : u.cam_settings;
    auto has=[&](uint16_t bit){return (cam & bit) == bit;};
    const bool wb_lock=cam && air::cam_wb_lock(cam), wb_kelvin=cam && air::cam_wb_kelvin(cam);
    // The VRX Pro's own tables (system/air/camera.hpp), by the value on the wire.
    auto table=[](const int* values,const char* const* labels,int n) {
        std::vector<ReceiverChoice> out;
        for(int i=0;i<n;++i) out.push_back({values?values[i]:i,labels[i]});
        return out;
    };
    auto levels=[](int max) {
        std::vector<ReceiverChoice> out;
        for(int k=0;k<=max;++k) out.push_back({k,air::cam_auto_label(k)});
        return out;
    };
    choice("Rotate",c.angle,c.angle_n || c.camera_n,has(air::kCamRotate),table(nullptr,air::kRotateLabels,2),cam_reason);
    // Scene: not listed where the air unit says it has none (the P1 Air: no
    // other tuning to switch to), as the VRX Pro's menu leaves it out.
    if(!cam || has(air::kCamScene))
        choice("Scene",c.scene,c.camera_n,has(air::kCamScene),table(air::kSceneVals,air::kSceneLabels,air::kSceneCount),cam_reason);
    std::vector<ReceiverChoice> ev=table(air::kEvSteps,air::kEvLabels,air::kEvCount);
    for(auto& x:ev) x.label+=" EV";
    choice("EV",c.ev_x10,c.camera_n,has(air::kCamEv),ev,cam_reason);
    // Auto, then what the air unit takes: the kelvin presets (wb, or an air
    // unit that lists nothing), then Lock (wb_lock, kestrel-air) - the VRX Pro's order.
    std::vector<ReceiverChoice> wb{{0,"Auto"}};
    if(wb_kelvin) for(int i=1;i<air::kWbCount;++i) wb.push_back({air::wb_kelvin(i),air::wb_label(i)});
    if(wb_lock) wb.push_back({air::wb_kelvin(air::kWbLock),air::wb_label(air::kWbLock)});
    choice("White Balance",c.awb,c.camera_n,has(air::kCamWb),wb,cam_reason);
    if(wb_lock && controls_["White Balance"].enabled)
        controls_["White Balance"].reason=wb_kelvin ?
            "Auto adapts white balance; Lock holds the current colors, a Kelvin preset the camera tuning's for that light, across restarts." :
            "Auto adapts white balance; Lock holds the current colors across restarts.";
    else if(cam!=air::kCamAll && wb_kelvin && controls_["White Balance"].enabled)
        controls_["White Balance"].reason="Auto adapts white balance; a Kelvin preset holds the camera tuning's colors for that light.";
    choice("Saturation",c.sat,c.camera_n,has(air::kCamSat),levels(air::kCamSatMax),cam_reason);
    choice("Contrast",c.contrast,c.camera_n,has(air::kCamContrast),levels(air::kCamContrastMax),cam_reason);
    choice("Sharpness",c.sharp,c.camera_n,has(air::kCamSharpness),levels(air::kCamSharpMax),cam_reason);
    choice("3D DNR",air::dnr_shown(c.dnr3d),c.dnr_n || c.camera_n,has(air::kCamDnr3d),table(air::kDnrVals,air::kDnrLabels,air::kDnrCount),cam_reason);
    choice("Focus Mode",c.focus,c.camera_n,has(air::kCamFocus),table(air::kFocusVals,air::kFocusLabels,air::kFocusCount),cam_reason);
    // Video Mode: a size, 1080p, 864p or 720p, each at the fastest rate the air
    // unit has it (air::mode_for_size), of the shape it runs (Aspect Ratio,
    // below, changes that), and at 50 where it has that, for a 100 Hz screen
    // (air::mode_50_for_size). What it has is what its info lists (modes=, the
    // P1 Air), else the universal modes plus any its features add.
    // The mode it runs is always listed, whatever its feature bits say (they
    // arrive after the mode at link-up) and at whatever rate it runs it: beside
    // its size's others where it is none of them ("1080p100", "1080p60").
    const bool known = c.video_mode >= 0 && c.video_mode < int(video_modes_.size());
    const bool now_4x3 = known && video_modes_[c.video_mode].is_4x3();
    std::vector<ReceiverChoice> modes;
    int listed = 0;
    auto list_mode = [&](int i) {
        const auto& m = video_modes_[i];
        modes.push_back({i, m.size + (m.fps > 0 ? std::to_string(m.fps) : "")});
    };
    for (const char* size : air::kVideoSizes) {
        auto has_mode = [&](int m) { return offered(u, m); };
        const int i = air::mode_for_size(video_modes_, size, now_4x3, has_mode);
        const int i50 = air::mode_50_for_size(video_modes_, size, now_4x3, has_mode);
        listed += i >= 0;
        if (i >= 0) list_mode(i);
        if (known && i != c.video_mode && i50 != c.video_mode && video_modes_[c.video_mode].size == size)
            list_mode(c.video_mode);
        if (i50 >= 0 && i50 != i) list_mode(i50);
    }
    // One size (a P1 Air whose sensor driver has no 720p modes, a 4:3 picture
    // that comes in one) is a reading, unless it runs at less than its rate.
    const bool one_mode = (u.modes_said || now_4x3) && modes.size() <= 1;
    choice("Video Mode", c.video_mode, c.mode_n && c.video_mode >= 0,
           (u.info.kestrel || u.stock) && !one_mode, modes,
           !one_mode ? "Requires a recognized air unit." :
           listed ? "This air unit has this size only: there is no other to pick." :
                     "This air unit lists no video mode this receiver has.");
    // Aspect Ratio: only where the air unit has a 4:3 picture (its info's
    // 4x3=). Each choice is a mode: the same size in that shape, else its largest.
    if(linked && (u.features & air::kFeat4x3))
        choice("Aspect Ratio",now_4x3,c.mode_n && c.video_mode >= 0,true,{{0,"16:9"},{1,"4:3"}});
    // Field of View, a reading: how far the mode it runs zooms in, where the air
    // unit says the share of the sensor's width it takes (fov=). The sides 4:3
    // leaves out are its shape, not a zoom: there it is the share of what 4:3 of
    // the 16:9 sensor could take, 3/4 of the width (73% -> 98%).
    if (linked && std::any_of(std::begin(u.mode_fov), std::end(u.mode_fov), [](uint8_t f) { return f > 0; })) {
        const int wide = known && c.mode_n && c.video_mode < 32 ? u.mode_fov[c.video_mode] : 0;
        auto& view = controls_["Field of View"];
        view.known = wide > 0;
        if (view.known) view.text = std::to_string(std::min(100, now_4x3 ? (wide * 4 + 2) / 3 : wide)) + "%";
    }
    choice("Max Bitrate",e.max_kbps,true,u.info.kestrel,table(air::kArMaxBrVals,air::kArMaxBrLabels,air::kArMaxBrCount),
           "Requires an fpvOS air unit.");
    // Strips: only where both ends can (the feature bit), not listed otherwise.
    if(linked && (u.features & air::kFeatStrips))
        choice("Strips",e.strips,true,true,table(air::kArStripsVals,air::kArStripsLabels,air::kArStripsCount));
    // Max Exposure: only where the air unit takes it live (its info's maxexp=1).
    if(linked && (u.features & air::kFeatMaxExp))
        choice("Max Exposure",e.max_exp_us,true,true,table(air::kArMaxExpVals,air::kArMaxExpLabels,air::kArMaxExpCount));
    // Anti-Flicker likewise (antiflicker=1).
    if(linked && (u.features & air::kFeatAntiFlicker))
        choice("Anti-Flicker",e.antiflicker_hz,true,true,
               table(air::kArAntiFlickerVals,air::kArAntiFlickerLabels,air::kArAntiFlickerCount));
    // Share the legacy menu's mode/level mapping and per-air-unit limits: the
    // saved level fitted to this air unit's list, as the link sends it. Known
    // once the air unit has said what it is (prj), as in the legacy menu.
    const int power_now=ar_pwr_fit(a.prj,a.tx_power_want_mw,a.fine);
    const bool power_known=a.tx_power_want_mw>0 && a.prj>0;
    const bool automatic=ar_pwr_is_auto(power_now);
    int tops[kArPwrTopsMax];
    const int count=ar_pwr_tops(a.prj,a.fine,automatic,tops);
    std::vector<ReceiverChoice> powers, power_modes;
    for(int i=0;i<count;++i) powers.push_back({tops[i],std::to_string(tops[i])+(automatic?"mW max":"mW")});
    for(int mode=0;mode<2;++mode)
        if(ar_pwr_pick(a.prj,a.fine,mode,ar_pwr_top(power_now))>=0)
            power_modes.push_back({mode,mode?"AUTO":"FIXED"});
    choice("power_mode",automatic,power_known,g.rf_caps & gnd::RF_CAP_POWER,power_modes,
           "The radio does not expose power control.");
    choice("power",ar_pwr_top(power_now),power_known,g.rf_caps & gnd::RF_CAP_POWER,powers,
           "The radio does not expose power control.");
    if(g.radio_fw!=1 && stock_bandwidth)
        choice("max_bw",g.max_bw_mhz==20?20:40,true,true,{{20,"20 MHz"},{40,"40 MHz"}});
    else
        choice("max_bw",g.max_bw_mhz,true,g.radio_fw==1,table(kArMaxBwVals,kArMaxBwLabels,kArMaxBwCount),"Requires Open8030.");

    choice("standby",u.standby,u.standby_n,true,{{0,"OFF"},{1,"ON"}});
    std::vector<ReceiverChoice> mcs{{-1,"AUTO"}};
    for(int i=0;i<12;++i) mcs.push_back({i,"MCS "+std::to_string(i)});
    choice("max_mcs",g.max_mcs,true,g.radio_fw==1,mcs,"Requires Open8030.");
    choice("link_profile",g.link_profile,true,g.radio_fw==1,{{0,"LOW LATENCY"},{1,"BALANCED"},{2,"QUALITY"}},"Requires Open8030.");
    controls_["link_profile"].help="How this receiver's radio trades picture for steady latency.";
    controls_["link_profile"].choice_help={
        "The radio drops its rate at the first errored frames, so few resends and steady latency; "
        "indoors the picture can get soft. OK applies it, no restart.",
        "The rate follows the signal, at most MCS 8 at 40 MHz, and resends repair what is lost: more "
        "picture than LOW LATENCY, steadier than QUALITY. The default. OK applies it, no restart.",
        "The rate follows the signal and resends repair what is lost: the most picture, latency "
        "varies more. OK applies it, no restart."};
    if(!controls_["link_profile"].enabled) controls_["link_profile"].choice_help.clear();
    auto& fw=controls_["radio_firmware"]; fw.known=true; fw.text=g.radio_fw?"OPEN8030":"STOCK";
    fw.reason="Native SDIO firmware is supplied by fpvOS; live firmware replacement is not supported.";
    auto& bind=controls_["bind"]; bind.known=true; bind.enabled=state.service.connected; bind.action=true;
    bind.text=g.bind_state==gnd::BIND_RUNNING?"ENTER: CANCEL":"ENTER: BIND";
    if(g.bind_state==gnd::BIND_RUNNING) bind.reason="Binding: "+std::to_string(g.bind_secs_left)+" seconds remaining.";
    else if(g.bind_state==gnd::BIND_FAILED) bind.reason="No air unit found. Press OK to retry.";
    else if(g.bind_state==gnd::BIND_OK) bind.reason="Binding succeeded.";
    state.controls=controls_;
    state.air_info.clear();
    if(linked && u.info.version) {
        state.air_info["model"]=u.info.get("model");
        if(state.air_info["model"].empty()) state.air_info["model"]=ar_air_name(a.prj);
        // As stock shows them (GlassesUI's Device Info), its placeholders
        // until the air unit has said (Model: "-.-", "--------", "-.-.-").
        const air::Info& i=u.info;
        char t[48];
        if(i.hw>0 && i.rf_hw>=0) {
            std::snprintf(t,sizeof(t),"%d.%d-%d.%d",i.hw>>4,i.hw&15,i.rf_hw>>4,i.rf_hw&15);
            state.air_info["hw_version"]=t;
        }
        if(i.hw>0 && a.prj>0 && !(p1 && !i.chipid)) {
            std::snprintf(t,sizeof(t),"%s%06X",ar_air_sn_prefix(a.prj),i.chipid&0xffffff);
            state.air_info["sn"]=t;
        }
        if(i.hw>0) {
            std::snprintf(t,sizeof(t),"%d.%d.%d",i.stock[0],i.stock[1],i.stock[2]);
            state.air_info["sw_version"]=t;
        }
        for(int i=0;i<u.info.kv_n;++i) state.air_info[u.info.kv[i].key]=u.info.kv[i].value;
        if(u.info.proto) state.air_info["proto"]=std::to_string(u.info.proto);
        std::string caps;
        for(int i=0;i<u.info.caps_n;++i) caps+=std::string(i?", ":"")+u.info.caps[i];
        if(!caps.empty()) state.air_info["caps"]=caps;
    }
}
std::string ReceiverControls::apply(const std::string& id,int value,uint64_t now) {
    BackendState current; current.service.connected=service_connected_; update(current,now); initialized_=false;
    const auto at=controls_.find(id);
    if(at==controls_.end() || !at->second.enabled) throw std::runtime_error(at==controls_.end()?"Control unavailable":at->second.reason);
    if(!at->second.action && std::none_of(at->second.choices.begin(),at->second.choices.end(),[&](const auto& x){return x.value==value;}))
        throw std::invalid_argument("Unsupported control value");
    if(id=="bind") {ground_.bind();return "Binding requested";}
    if(id=="Max Bitrate") encoder_.set_max_bitrate(value);
    else if(id=="Strips") encoder_.set_strips(value);
    else if(id=="Max Exposure") encoder_.set_max_exposure(value);
    else if(id=="Anti-Flicker") encoder_.set_antiflicker(value);
    else if(id=="Video Mode") camera_.set_mode(value);
    else if(id=="Aspect Ratio") {
        const int now_mode=camera_.state().video_mode;
        const auto u=unit_.state();
        if(now_mode<0 || now_mode>=int(video_modes_.size())) throw std::runtime_error("Waiting for the air unit's settings.");
        if(video_modes_[now_mode].is_4x3()!=(value!=0)) {
            const int mode=air::mode_for_aspect(video_modes_,value!=0,video_modes_[now_mode].size,[&](int i){return offered(u,i);});
            if(mode<0) throw std::invalid_argument("This air unit has no such picture");
            camera_.set_mode(mode);
        }
    }
    else if(id=="power" || id=="power_mode") {
        const auto a=air_.state();
        const int now_mw=ar_pwr_fit(a.prj,a.tx_power_want_mw,a.fine);
        const bool mode=id=="power_mode" ? value!=0 : ar_pwr_is_auto(now_mw);
        const int top=id=="power" ? value : ar_pwr_top(now_mw);
        const int encoded=ar_pwr_pick(a.prj,a.fine,mode,top);
        if(encoded<0) throw std::invalid_argument("Unsupported TX power mode");
        air_.set_tx_power(encoded);
    }
    else if(id=="max_bw") ground_.set_max_bandwidth(value);
    else if(id=="standby") unit_.set_standby(value!=0);
    else if(id=="max_mcs") ground_.set_max_mcs(value);
    else if(id=="link_profile") ground_.set_link_profile(value);
    else {
        const std::map<std::string,air::CameraField> fields{{"Rotate",air::CameraField::ANGLE},{"Scene",air::CameraField::SCENE},
            {"EV",air::CameraField::EV},{"White Balance",air::CameraField::AWB},{"Saturation",air::CameraField::SAT},
            {"Contrast",air::CameraField::CONTRAST},{"Sharpness",air::CameraField::SHARPNESS},{"3D DNR",air::CameraField::DNR3D},{"Focus Mode",air::CameraField::FOCUS}};
        auto f=fields.find(id); if(f==fields.end()) throw std::invalid_argument("Unknown receiver control");
        camera_.set(f->second,value);
    }
    // A queued transport operation is not an acknowledgement from the hardware.
    return "Change requested; waiting for receiver/air-unit state";
}
}
