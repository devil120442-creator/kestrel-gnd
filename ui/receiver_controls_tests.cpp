#include "ui/receiver_controls.hpp"
#include "ui/controller.hpp"
#include "system/air/power.hpp"
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <stdexcept>
using namespace kestrel_ui;
namespace {
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class I, class S> struct Fake : I {
    S value{}; uint32_t revision=1; int calls=0, last=0;
    S state() const override { return value; }
    uint32_t version() const override { return revision; }
    void watch(bus::Waker*) override {}
    Ticket request(int v) { ++calls; last=v; return {uint32_t(calls),v}; }
};
struct Camera : Fake<air::Camera,air::CameraState> {
    air::CameraField field{};
    Ticket set(air::CameraField f,int v) override { field=f; return request(v); }
    Ticket set_mode(int v) override { return request(v); }
};
struct Encoder : Fake<air::Encoder,air::EncoderState> { Ticket set_max_bitrate(int v) override { return request(v); } Ticket set_max_exposure(int v) override { return request(v); } Ticket set_antiflicker(int v) override { return request(v); } Ticket set_strips(int v) override { return request(v); } };
struct Air : Fake<air::Radio,air::RadioState> { bool take_resend(air::Resend&) override {return false;} uint64_t resends_dropped() const override {return 0;} Ticket set_tx_power(int v) override { return request(v); } };
struct Unit : Fake<air::Unit,air::UnitState> {
    Ticket set_standby(bool v) override { return request(v); }
    Ticket set_logs(bool v) override { return request(v); }
};
struct Ground : Fake<gnd::Radio,gnd::RadioState> {
    Ticket set_firmware(int v) override {return request(v);}
    Ticket set_link_profile(int v) override {return request(v);}
    Ticket set_frame(int v) override {return request(v);}
    Ticket set_max_mcs(int v) override {return request(v);}
    Ticket set_max_bandwidth(int v) override {return request(v);}
    Ticket set_steady(bool v) override {return request(v);}
    Ticket set_channel(int v) override {return request(v);}
    Ticket set_channel_auto(bool) override {return {};}
    void region_changed() override {}
    void search_channels() override {request(0);}
    void scan_screen(bool) override {}
    void bind() override {request(0);}
    bool take_scan(gnd::ScanSample&) override {return false;}
    bool take_rate(float&) override {return false;}
    uint64_t dropped() const override {return 0;}
};
}
int main() {
    try {
        Camera camera; Encoder encoder; Air air; Unit unit; Ground ground;
        ReceiverControls controls(camera,encoder,air,unit,ground,
                                  {{"720p50",0x40000,50,"720p"},{"720p60",0,60,"720p"},{"720p90",0x4000,90,"720p"},{"720p100",0,100,"720p"},
                                   {"864p120",0x40,120,"864p"},{"864p144",0x100,144,"864p"},
                                   {"1080p50",0x40000,50,"1080p"},{"1080p60",0,60,"1080p"},{"1080p100",0,100,"1080p"},{"1080p120",0x20000,120,"1080p"}});
        Model model; Controller controller(model); auto& state=model.backend;
        const auto now=monotonic_us();
        state.service.connected=true;
        ground.value.link.active=true; ground.value.link.state=gnd::kLinkUp;
        ground.value.link.last_update_ms=now/1000;
        ground.value.radio_fw=1; ground.value.rf_caps=gnd::RF_CAP_POWER;
        camera.value.camera_n=1; unit.value.info.version=true; unit.value.info.kestrel=true;
        unit.value.info.kv_n=1; std::strcpy(unit.value.info.kv[0].key,"model");
        std::strcpy(unit.value.info.kv[0].value,"BETAFPV P1 Air");
        ground.value.dist_m=42; ground.value.link.bw_step=4;
        ground.value.link.air_pwr_mw=101; ground.value.video_mbps=4.5f;
        ground.value.link.rx_data_rate_kbps=9700;
        unit.value.low_power=true; unit.value.vtx_temp_valid=false;
        controls.update(state,now);
        check(state.link.distance_m==42 && state.link.bandwidth_step==4 && state.link.air_power_mw==101 &&
              state.link.video_mbps==4.5f && state.link.link_mbps==9.7f && state.link.standby && !state.link.vtx_temperature_valid,
              "HUD consumes calibrated native units and actual standby without fabricating temperature");
        check(!state.controls.at("EV").enabled,"P1 settings echoes must not enable missing ISP controls");
        {
            // Video Mode: every size and rate the air unit has, largest and
            // fastest first, and always the one it runs (its bits arrive after).
            auto offered=[&]{ std::string s; for(const auto& m:state.controls.at("Video Mode").choices) s+=m.label+" "; return s; };
            auto stands=[&]{ std::string s; for(const auto& m:state.controls.at("Video Mode").choices) s+=std::to_string(m.value)+" "; return s; };
            auto changed=[&]{ ++camera.revision; ++unit.revision; controls.update(state,now); };
            camera.value.mode_n=1; camera.value.video_mode=3; unit.value.features=0; changed();
            check(offered()=="1080p100 1080p60 720p100 720p60 " && stands()=="8 7 3 1 ","Video Mode offers any air unit the four modes all have");
            unit.value.features=0x40|0x100; changed();
            check(offered()=="1080p100 1080p60 864p144 864p120 720p100 720p60 " && stands()=="8 7 5 4 3 1 ","Video Mode adds both 864p modes");
            unit.value.features=0x4000; changed();
            check(offered()=="1080p100 1080p60 720p100 720p90 720p60 " && stands()=="8 7 3 2 1 ","Video Mode adds 720p90 where the air unit has it");
            unit.value.features=0x20040; unit.value.mode_fov[9]=97; camera.value.video_mode=9; changed();
            check(offered()=="1080p120 1080p100 1080p60 864p120 720p100 720p60 " && stands()=="9 8 7 4 3 1 " && state.controls.at("Field of View").text=="97%",
                  "Video Mode adds 1080p120 on a Lite+, its field of view under it");
            camera.value.video_mode=8; changed();
            check(offered()=="1080p120 1080p100 1080p60 864p120 720p100 720p60 ","The list does not change with the mode it runs");
            std::memset(unit.value.mode_fov,0,sizeof(unit.value.mode_fov));
            unit.value.features=0; camera.value.video_mode=5; changed();
            check(offered()=="1080p100 1080p60 864p144 720p100 720p60 " && state.controls.at("Video Mode").value==5,
                  "Video Mode names the running mode before its feature bit arrives");
            camera.value.video_mode=7; changed();
            check(offered()=="1080p100 1080p60 720p100 720p60 " && state.controls.at("Video Mode").value==7,"A slower mode running is listed once");
            // 50 fps where the air unit has it.
            unit.value.features=0x40040; camera.value.video_mode=8; changed();
            check(offered()=="1080p100 1080p60 1080p50 864p120 720p100 720p60 720p50 " && stands()=="8 7 6 4 3 1 0 ","Video Mode adds 1080p50 and 720p50");
            camera.value.video_mode=6; changed();
            check(offered()=="1080p100 1080p60 1080p50 864p120 720p100 720p60 720p50 " && state.controls.at("Video Mode").value==6,"1080p50 running is listed once");
            camera.value.video_mode=7;
            unit.value.modes_said=true; unit.value.video_modes=1u<<0|1u<<1|1u<<2|1u<<3|1u<<6|1u<<7; changed();
            check(offered()=="1080p60 1080p50 720p100 720p90 720p60 720p50 ","A P1 Air's list with 50 fps");
            unit.value.modes_said=false; unit.value.video_modes=0;
            // An air unit that lists its modes (modes=) is offered those, and
            // no other its feature bits would give.
            unit.value.modes_said=true; unit.value.video_modes=1u<<1|1u<<7; unit.value.features=0x40;
            camera.value.video_mode=7; changed();
            check(offered()=="1080p60 720p60 " && stands()=="7 1 ","Video Mode offers only the modes the air unit lists");
            check(state.controls.at("Video Mode").enabled,"Video Mode is a choice where it lists two");
            auto refused=[&](int mode){
                try { controls.apply("Video Mode",mode,now); } catch(const std::invalid_argument&) { return camera.calls==0; }
                return false;
            };
            check(refused(3),"A mode the air unit does not list is not asked for");
            // The P1 Air: 720p90 and 1080p60, 720p90 asked for at 90; not
            // 720p60, 720p100 or 1080p100, which it would run as 1080p60, at
            // 90 and at 60.
            unit.value.video_modes=1u<<2|1u<<7; unit.value.features=0x4000; changed();
            check(offered()=="1080p60 720p90 " && stands()=="7 2 " && state.controls.at("Video Mode").enabled,
                  "Video Mode offers a P1 Air its two modes");
            check(refused(1) && refused(3) && refused(8),"A P1 Air is not asked for 720p60, 720p100 or 1080p100");
            check(refused(0) && refused(6),"A P1 Air is not asked for 50 fps");
            // With its faster clock 720p100 too, and each mode's field of view
            // where it says it (fov=): the 720p modes are its centre 1280 columns.
            unit.value.video_modes=1u<<2|1u<<3|1u<<7; unit.value.mode_fov[2]=67; unit.value.mode_fov[3]=67;
            unit.value.mode_fov[7]=100; changed();
            check(offered()=="1080p60 720p100 720p90 " && stands()=="7 3 2 " && state.controls.at("Field of View").text=="100%" &&
                  !state.controls.at("Field of View").enabled,"Field of View reads the running mode's, where the air unit says it");
            camera.value.video_mode=3; changed();
            check(state.controls.at("Field of View").text=="67%","A P1 Air's 720p100 is its centre: 67%");
            camera.value.video_mode=7;
            std::memset(unit.value.mode_fov,0,sizeof(unit.value.mode_fov));
            unit.value.video_modes=1u<<2|1u<<7; changed();
            check(offered()=="1080p60 720p90 " && !state.controls.count("Field of View"),"No Field of View where none is said");
            // A P1 Air whose sensor driver has no 720p modes: 1080p60 alone,
            // named, with nothing to pick.
            unit.value.video_modes=1u<<7; unit.value.features=0; changed();
            check(offered()=="1080p60 ","Video Mode offers a P1 Air its 1080p60 alone");
            check(!state.controls.at("Video Mode").enabled &&
                  state.controls.at("Video Mode").reason.find("only")!=std::string::npos,
                  "Video Mode is a reading where the air unit runs one mode");
            // Listed but none of the list's: the one it runs, named.
            unit.value.video_modes=0; camera.value.video_mode=4; changed();
            check(offered()=="864p120 " && !state.controls.at("Video Mode").enabled,
                  "Video Mode names the running mode an unknown list leaves out, and offers no other");
            camera.value.mode_n=0; camera.value.video_mode=0; unit.value.features=0;
            unit.value.modes_said=false; unit.value.video_modes=0; changed();
        }
        {
            // Aspect Ratio: only with an air unit that has 4:3; Video Mode then
            // lists that shape's sizes, and the row keeps the size where it can.
            using VM=ReceiverControls::VideoMode;
            ReceiverControls both(camera,encoder,air,unit,ground,
                {VM{"1080p60",0,60,"1080p"},VM{"1080p100",0,100,"1080p"},VM{"864p120",0x40,120,"864p"},
                 VM{"1056p100",air::kFeat4x3,100,"1080p"},VM{"1056p120",air::kFeat4x3,120,"1080p"}});
            BackendState st=state;
            auto look=[&]{ ++camera.revision; ++unit.revision; both.update(st,now); };
            auto modes=[&]{ std::string s; for(const auto& m:st.controls.at("Video Mode").choices) s+=m.label+" "; return s; };
            unit.value.modes_said=false; unit.value.video_modes=0;
            camera.value.mode_n=1; camera.value.video_mode=1; unit.value.features=0x40; look();
            check(!st.controls.count("Aspect Ratio") && modes()=="1080p100 1080p60 864p120 ","No Aspect Ratio for an air unit without 4:3");
            unit.value.features=0x40|air::kFeat4x3; unit.value.video_modes=1u<<3|1u<<4; look();
            check(st.controls.at("Aspect Ratio").value==0 && st.controls.at("Aspect Ratio").enabled &&
                  modes()=="1080p100 1080p60 864p120 ","16:9: its own modes only");
            const auto calls=camera.calls;
            both.apply("Aspect Ratio",0,now);
            check(camera.calls==calls,"The aspect it has: nothing asked");
            both.apply("Aspect Ratio",1,now);
            check(camera.calls==calls+1 && camera.last==4,"1080p -> 4:3 at its fastest");
            camera.value.video_mode=2; look(); both.apply("Aspect Ratio",1,now);
            check(camera.last==4,"864p, which 4:3 has not here -> its largest");
            camera.value.video_mode=4; look();
            unit.value.mode_fov[4]=73; look();
            check(st.controls.at("Field of View").text=="98%","4:3: the sides it leaves out are not counted");
            std::memset(unit.value.mode_fov,0,sizeof(unit.value.mode_fov)); look();
            check(st.controls.at("Aspect Ratio").value==1 && modes()=="1080p120 1080p100 " && st.controls.at("Video Mode").enabled,
                  "4:3: its own modes only");
            unit.value.video_modes=1u<<4; look();
            check(modes()=="1080p120 " && !st.controls.at("Video Mode").enabled,"4:3 in one mode: named, nothing to pick");
            unit.value.video_modes=1u<<3|1u<<4; look();
            both.apply("Aspect Ratio",0,now);
            check(camera.last==1,"4:3 1080p -> 1080p100");
            camera.value.mode_n=0; camera.value.video_mode=0; unit.value.features=0; unit.value.video_modes=0; controls.update(state,now);
        }
        {
            // Strips: listed only where both ends can (the feature bit), after
            // Max Bitrate, the air unit's count by value.
            check(!state.controls.count("Strips"),"Strips not listed without the feature bit");
            unit.value.features=air::kFeatStrips; encoder.value.strips=2; ++unit.revision; ++encoder.revision;
            controls.update(state,now);
            const auto& strips=state.controls.at("Strips");
            check(strips.enabled && strips.choices.size()==4 && strips.choices[0].label=="OFF" && strips.choices[3].value==4,
                  "Strips offers OFF/2/3/4 where both ends can");
            model.tab=0;
            const auto rows=model.rows(now);
            check(rows[2].id=="Strips" && rows[2].value=="2" && rows[2].editable,"Strips follows Max Bitrate and shows the count");
            controls.apply("Strips",3,now);
            check(encoder.calls==1 && encoder.last==3,"Strips asks the encoder for the count");
            encoder.calls=0; unit.value.features=0; ++unit.revision; controls.update(state,now);
            check(!state.controls.count("Strips"),"Strips goes when the bit does");
            // Max Exposure: listed only where the air unit takes it live, after
            // Max Bitrate and Strips, in us on the wire.
            check(!state.controls.count("Max Exposure"),"Max Exposure not listed without maxexp=1");
            unit.value.features=air::kFeatStrips|air::kFeatMaxExp; encoder.value.max_exp_us=4000;
            ++unit.revision; ++encoder.revision; controls.update(state,now);
            const auto& exp=state.controls.at("Max Exposure");
            check(exp.enabled && exp.choices.size()==9 && exp.choices[3].value==4000 && exp.choices[8].label=="OFF",
                  "Max Exposure offers 1 to 10 ms and OFF");
            const auto rows2=model.rows(now);
            check(rows2[2].id=="Strips" && rows2[3].id=="Max Exposure" && rows2[3].value=="4 ms" && rows2[3].editable,
                  "Max Exposure follows Strips and shows the cap");
            controls.apply("Max Exposure",2000,now);
            check(encoder.calls==1 && encoder.last==2000,"Max Exposure asks the encoder for the cap in us");
            encoder.calls=0; unit.value.features=air::kFeatMaxExp; ++unit.revision; controls.update(state,now);
            check(model.rows(now)[2].id=="Max Exposure","Max Exposure follows Max Bitrate without Strips");
            unit.value.features=0; ++unit.revision; controls.update(state,now);
            check(!state.controls.count("Max Exposure"),"Max Exposure goes when maxexp does");
            // Anti-Flicker: listed only where the air unit takes it live, after
            // Max Exposure, in Hz on the wire.
            check(!state.controls.count("Anti-Flicker"),"Anti-Flicker not listed without antiflicker=1");
            unit.value.features=air::kFeatMaxExp|air::kFeatAntiFlicker; encoder.value.antiflicker_hz=50;
            ++unit.revision; ++encoder.revision; controls.update(state,now);
            const auto& af=state.controls.at("Anti-Flicker");
            check(af.enabled && af.choices.size()==3 && af.choices[0].value==0 && af.choices[0].label=="OFF" &&
                  af.choices[1].value==50 && af.choices[1].label=="50 Hz" &&
                  af.choices[2].value==60 && af.choices[2].label=="60 Hz","Anti-Flicker offers OFF, 50 Hz and 60 Hz");
            const auto rows3=model.rows(now);
            check(rows3[2].id=="Max Exposure" && rows3[3].id=="Anti-Flicker" && rows3[3].value=="50 Hz" && rows3[3].editable,
                  "Anti-Flicker follows Max Exposure and shows the frequency");
            controls.apply("Anti-Flicker",60,now);
            check(encoder.calls==1 && encoder.last==60,"Anti-Flicker asks the encoder for the frequency in Hz");
            encoder.calls=0; unit.value.features=air::kFeatAntiFlicker; ++unit.revision; controls.update(state,now);
            check(model.rows(now)[2].id=="Anti-Flicker","Anti-Flicker follows Max Bitrate without the others");
            unit.value.features=0; ++unit.revision; controls.update(state,now);
            check(!state.controls.count("Anti-Flicker"),"Anti-Flicker goes when antiflicker does");
        }
        check(state.controls.at("Max Bitrate").enabled,"P1 bitrate is supported");
        {
            // The VRX Pro's tables, by the value on the wire: an air unit
            // whose info lists no camera settings (the Lite) takes them all.
            std::strcpy(unit.value.info.kv[0].value,"Ascent Lite"); ++unit.revision; controls.update(state,now);
            const auto& rotate=state.controls.at("Rotate").choices;
            check(rotate.size()==2 && rotate[0].value==0 && rotate[1].value==1 && rotate[1].label=="180",
                  "Rotate sends 0/1 as the VRX Pro does, shown as 0/180");
            const auto& wb=state.controls.at("White Balance").choices;
            check(wb.size()==32 && wb.front().label=="Auto" && wb[1].value==4000 && wb.back().value==7000 && wb.back().label=="7000K",
                  "White balance is Auto plus 4000-7000 K");
            const auto& rates=state.controls.at("Max Bitrate").choices;
            check(rates.size()==13 && rates.front().label=="AUTO" && rates.back().value==40000,"Bitrate list is the VRX Pro's");
            check(state.controls.at("Scene").enabled && state.controls.at("Focus Mode").enabled,
                  "An air unit that lists no camera settings takes every one");
            // Focus Mode as the air unit takes it: 0 is its Auto, 2 its off.
            const auto& focus=state.controls.at("Focus Mode").choices;
            check(focus.size()==3 && focus[0].value==2 && focus[0].label=="OFF" && focus[1].value==0 &&
                  focus[1].label=="AUTO" && focus[2].value==1 && focus[2].label=="ON","Focus Mode is OFF (2), AUTO (0), ON (1)");
            check(state.controls.at("Focus Mode").value==0,"An air unit that was never told shows AUTO, which is what it does");
            // 3D DNR: the air unit's default 1 is its tuning's own, Auto here.
            const int dnr_was=camera.value.dnr3d;
            for(int v: {1,5,9}) {
                camera.value.dnr3d=v; ++camera.revision; controls.update(state,now);
                check(state.controls.at("3D DNR").value==5,"3D DNR 1, 5 and a value the air unit does not know show as Auto");
            }
            for(int v: {0,2,3,4}) {
                camera.value.dnr3d=v; ++camera.revision; controls.update(state,now);
                check(state.controls.at("3D DNR").value==v,"3D DNR Off, Low, Mid and High show as they are");
            }
            camera.value.dnr3d=dnr_was; ++camera.revision; controls.update(state,now);
            std::strcpy(unit.value.info.kv[0].value,"BETAFPV P1 Air"); ++unit.revision; controls.update(state,now);
        }
        // Radio choices use wire values, preserve power mode, and reject
        // unsupported levels rather than exposing a combined mode/level list.
        air.value.prj=AR_AIR_LITE; air.value.tx_power_want_mw=25; ++air.revision;
        ground.value.max_bw_mhz=40; ++ground.revision; controls.update(state,now);
        check(state.controls.at("max_bw").choices.size()==5 && state.controls.at("max_bw").value==40,
              "Open8030 exposes AUTO and 5/10/20/40 MHz");
        state.vrx.connected=true;state.vrx.mcs=5;state.vrx.stamp_us=now;model.tab=1;
        const auto radio_rows=model.rows(now);
        auto has_row=[&](const char* id){return std::any_of(radio_rows.begin(),radio_rows.end(),
            [&](const auto& row){return row.id==id;});};
        check(has_row("max_bw") && has_row("power_mode"),"Native radio menu exposes both new controls");
        model.tab=0;
        controls.apply("max_bw",20,now);
        check(ground.last==20,"Bandwidth sends MHz, not menu index");
        controls.apply("max_bw",0,now); check(ground.last==0,"AUTO sends zero");
        bool bad_bw=false;
        try {controls.apply("max_bw",80,now);} catch(const std::invalid_argument&) {bad_bw=true;}
        check(bad_bw,"Reject unsupported bandwidth");
        // Link Profile: the radio config's profile index, sent live.
        check(has_row("link_profile") && state.controls.at("link_profile").choices.size()==3 &&
              state.controls.at("link_profile").value==1,"Native radio menu offers the three link profiles, BALANCED by default");
        controls.apply("link_profile",2,now); check(ground.last==2,"QUALITY sends profile 2");
        controls.apply("link_profile",0,now); check(ground.last==0,"LOW LATENCY sends profile 0");
        bool bad_profile=false;
        try {controls.apply("link_profile",3,now);} catch(const std::invalid_argument&) {bad_profile=true;}
        check(bad_profile,"Reject an unknown link profile");
        controls.apply("power_mode",1,now);
        check(air.last==101,"Stock Lite AUTO selects its supported 100mW cap");
        air.value.tx_power_want_mw=101; ++air.revision; controls.update(state,now);
        check(state.controls.at("power").choices.size()==1 && state.controls.at("power").value==100,
              "Stock AUTO exposes only supported cap, separate from mode");
        controls.apply("power_mode",0,now); check(air.last==100,"FIXED preserves AUTO cap");
        // A level saved for another air unit (500mW AUTO from a Lite+) reads
        // as what this one runs, fitted as the link sends it: 100mW AUTO.
        air.value.tx_power_want_mw=501; ++air.revision; controls.update(state,now);
        check(state.controls.at("power_mode").value==1 && state.controls.at("power").value==100,
              "Saved power is fitted to the connected air unit");
        controls.apply("power_mode",0,now); check(air.last==100,"FIXED from a fitted AUTO keeps its level");
        // Before the air unit has said what it is, its levels are not known.
        air.value.prj=0; ++air.revision; controls.update(state,now);
        check(!state.controls.at("power").enabled && !state.controls.at("power_mode").enabled,
              "Power waits for the air unit's type");
        air.value.prj=AR_AIR_P1;air.value.fine=1;air.value.tx_power_want_mw=151;++air.revision;
        controls.update(state,now); controls.apply("power",200,now);
        check(air.last==201,"P1 power level edit preserves AUTO encoding");
        bool bad_power=false;
        try {controls.apply("power",500,now);} catch(const std::invalid_argument&) {bad_power=true;}
        check(bad_power,"P1 never offers unsupported 500mW");
        // The GT Pro 4W: up to 4 W, in watts from 1 W, and never past its list.
        air.value.prj=AR_AIR_GT_PRO;air.value.tx_power_want_mw=26;++air.revision;controls.update(state,now);
        {
            const auto& p=state.controls.at("power").choices;
            check(p.size()==7 && p.front().value==25 && p.back().value==4000 && p.back().label=="4W max" &&
                  p[5].label=="2.5W max" && p[3].label=="500mW max","GT Pro offers stock's levels up to 4 W");
            check(state.controls.at("power").value==25,"GT Pro starts on 25 mW");
        }
        controls.apply("power",4000,now); check(air.last==4001,"4 W in AUTO sends 4001");
        air.value.tx_power_want_mw=4001;++air.revision;controls.update(state,now);
        controls.apply("power_mode",0,now); check(air.last==4000,"4 W FIXED sends 4000");
        air.value.prj=AR_AIR_P1;air.value.tx_power_want_mw=4001;++air.revision;controls.update(state,now);
        check(state.controls.at("power").value==200,"4 W chosen for a GT Pro is 200 mW on a P1 Air");
        air.value.tx_power_want_mw=151;++air.revision;controls.update(state,now);
        ground.value.radio_fw=0;++ground.revision;controls.update(state,now);
        check(!state.controls.at("max_bw").enabled,"Native width control requires Open8030");
        ground.value.radio_fw=1;ground.value.link.active=false;++ground.revision;controls.update(state,now);
        check(!state.controls.at("max_bw").enabled && !state.controls.at("power_mode").enabled,
              "Disconnected radio cannot apply power or bandwidth");
        ground.value.link.active=true;++ground.revision;controls.update(state,now);
        ground.calls=0;air.calls=0;
        controls.apply("Max Bitrate",18000,now);
        check(encoder.calls==1 && encoder.last==18000,"Bitrate uses kbps, not an option index");
        bool rejected=false;
        try {controls.apply("Max Bitrate",18,now);} catch(const std::invalid_argument&) {rejected=true;}
        check(rejected && encoder.calls==1,"Invalid value must not reach transport");
        // Its info's cam_ctrl=, and the camera settings the link reads in it
        // (Ar8030Link::note_air_info: all of them where it has none).
        auto cam_ctrl=[&](const char* list) {
            unit.value.info.kv_n=list?2:1;
            std::strcpy(unit.value.info.kv[1].key,"cam_ctrl");
            std::strcpy(unit.value.info.kv[1].value,list?list:"");
            unit.value.cam_settings=list?air::cam_settings_of(list):air::kCamAll;
            ++unit.revision; controls.update(state,now);
        };
        cam_ctrl("ev,wb_lock");
        check(state.controls.at("EV").enabled && state.controls.at("White Balance").enabled,"P1 advertises implemented controls explicitly");
        check(!state.controls.at("Saturation").enabled && !state.controls.at("Rotate").enabled,"Capability list does not enable unrelated controls");
        controls.apply("White Balance",-1,now);
        check(camera.field==air::CameraField::AWB && camera.last==-1,"P1 lock uses its advertised value");
        rejected=false;
        try{controls.apply("White Balance",5200,now);}catch(const std::invalid_argument&){rejected=true;}
        check(rejected,"Uncalibrated Kelvin presets are not offered on P1");
        camera.value.ev_x10=-7;camera.value.awb=-1;++camera.revision;
        controls.update(state,now);
        model.menu_open=true;model.side=1;model.tab=0;model.selected=3;model.stage=MenuStage::Browse;
        controller.apply_receiver=[&](const std::string& id,int v){return controls.apply(id,v,monotonic_us());};
        // No Scene row where the air unit has none: EV follows Rotate.
        check(model.rows(now)[3].id=="EV" && model.rows(now)[3].value=="-0.7 EV" && model.rows(now)[4].value=="Lock",
              "Camera readback updates EV and signed WB lock");
        controller.key(Key::Enter);controller.key(Key::Down);controller.key(Key::Enter);
        check(camera.field==air::CameraField::EV && camera.last==-3,"Next edit starts from reported EV");
        check(model.rows(now)[3].value=="-0.7 EV","Request alone must not claim application");
        camera.value.ev_x10=-3;++camera.revision;controls.update(state,now);
        check(model.rows(now)[3].value=="-0.3 EV","Applied camera report completes edit");
        cam_ctrl("not_ev,wb_lock_extra");
        check(!state.controls.at("EV").enabled && !state.controls.at("White Balance").enabled,"Capability tokens require an exact match");
        cam_ctrl("rotate,ev,wb,wb_lock,sat,contrast,sharpness,3dnr");
        check(state.controls.at("Rotate").enabled && state.controls.at("Saturation").enabled &&
              state.controls.at("Contrast").enabled && state.controls.at("Sharpness").enabled &&
              state.controls.at("3D DNR").enabled,"P1 advertising its ISP settings enables them");
        check(!state.controls.count("Scene") && !state.controls.at("Focus Mode").enabled,
              "Unlisted P1 controls: Scene not listed, Focus Mode unavailable");
        controls.apply("White Balance",5200,now);
        check(camera.field==air::CameraField::AWB && camera.last==5200,"P1 advertising wb takes Kelvin presets");
        controls.apply("White Balance",-1,now);
        check(camera.field==air::CameraField::AWB && camera.last==-1,"P1 keeps Lock current beside Kelvin presets");
        cam_ctrl(nullptr);
        check(!state.controls.at("EV").enabled,"Reconnecting to older P1 firmware disables missing controls");
        std::strcpy(unit.value.info.kv[0].value,"Ascent Lite"); ++unit.revision;
        controls.update(state,now);
        controls.apply("White Balance",5200,now);
        check(camera.field==air::CameraField::AWB && camera.last==5200,"White balance uses Kelvin");
        controls.apply("EV",-7,now);
        check(camera.field==air::CameraField::EV && camera.last==-7,"EV uses tenths, including negative values");
        rejected=false;
        try{controls.apply("White Balance",-1,now);}catch(const std::invalid_argument&){rejected=true;}
        check(rejected,"A Lite that lists nothing has no Lock current");
        cam_ctrl("rotate,scene,ev,wb,wb_lock,sat,contrast,sharpness,3dnr,focus");
        check(state.controls.at("Rotate").enabled && state.controls.at("Scene").enabled &&
              state.controls.at("Focus Mode").enabled && state.controls.at("3D DNR").enabled,"A Lite listing all its settings keeps every row");
        controls.apply("White Balance",-1,now);
        check(camera.field==air::CameraField::AWB && camera.last==-1,"A Lite listing wb_lock takes Lock current");
        controls.apply("White Balance",5200,now);
        check(camera.field==air::CameraField::AWB && camera.last==5200,"A Lite keeps the Kelvin presets beside Lock current");
        cam_ctrl(nullptr);
        controls.update(state,now);
        state.vrx.connected=true; state.vrx.mcs=5; state.vrx.stamp_us=now;
        model.menu_open=true; model.side=1; model.tab=0; model.selected=1; model.stage=MenuStage::Browse;
        controller.apply_receiver=[&](const std::string& id,int v){return controls.apply(id,v,monotonic_us());};
        controller.key(Key::Enter); controller.key(Key::Down); controller.key(Key::Back);
        check(encoder.calls==1 && model.pending("Max Bitrate"),"Arrows and Back stage without sending");
        controller.key(Key::Enter); controller.key(Key::Enter);
        check(encoder.calls==2 && encoder.last==6000 && !model.pending("Max Bitrate"),"OK applies actual value exactly once");
        check(model.rows(now)[1].value=="AUTO","Queued request is not a hardware readback");
        controller.key(Key::Enter); controller.key(Key::Down);
        ground.value.link.active=false; ++ground.revision; controls.update(state,now);
        controller.tick(now);
        check(model.stage==MenuStage::Browse && !model.pending("Max Bitrate"),"Disconnect cancels pending remote edit");
        check(encoder.calls==2,"Disconnect must not send a stale setting");
        ground.value.link.active=true; ++ground.revision; controls.update(state,now);
        check(model.rows(now)[1].value=="AUTO","Reconnect follows live value without stale preview");
        controller.apply_receiver=[](const std::string&,int)->std::string {throw std::runtime_error("transport down");};
        controller.key(Key::Enter); controller.key(Key::Down); controller.key(Key::Enter);
        check(!model.pending("Max Bitrate") && model.rows(now)[1].value=="AUTO","Failed apply clears preview");
        check(model.feedback.find("transport down")!=std::string::npos,"Apply error is visible");
        controls.update(state,now+6000001);
        check(!state.controls.at("Max Bitrate").enabled && state.air_info.empty(),"Stale radio data disables controls and identity");
        ground.value.link.active=false; ++ground.revision; controls.update(state,now);
        controls.apply("bind",0,now);
        check(ground.calls==1,"Binding available without an air connection");
        std::puts("PASS: receiver values, capability gating, staged edits, disconnect and failure recovery");
        return 0;
    } catch(const std::exception& e) {std::fprintf(stderr,"FAIL: %s\n",e.what()); return 1;}
}
