#include "display/mode_trial.hpp"
#include "display/ascent_kms_mode.hpp"
#include "display/screen_watch.hpp"
#include <stdexcept>
#include <cstdio>
static void check(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}
int main() {try {
        check(display::AscentMode{720,60}.scales_down() && display::AscentMode{1080,60}.scales_down() &&
              display::AscentMode{720,50}.scales_down(), "720p50/60 and 1080p: the screen shrinks");
        check(!display::AscentMode{720,100}.scales_down() && !display::AscentMode{720,120}.scales_down(),
              "720p100/120: the decoder shrinks");
        display::ModeTrial trial(1080);
        trial.select(720); trial.restart=false; trial.started(100);
        check(trial.pending && trial.current==720 && trial.confirmed==1080, "Trial does not replace saved mode");
        check(!trial.tick(15000099), "Mode remains visible throughout confirmation interval");
        check(trial.tick(15000100) && trial.restart && trial.current==1080 && !trial.pending, "Unconfirmed mode reverts");
        trial.restart=false; trial.select(720); trial.started(200); trial.keep();
        check(!trial.tick(99999999) && trial.confirmed==720, "Confirmed mode survives timeout");
        trial.select(1080); trial.revert();
        check(trial.current==720 && !trial.pending, "Failed trial restores most recently confirmed mode");
        bool bad_mode=false;try {trial.select(800);}catch(const std::invalid_argument&) {bad_mode=true;}
        check(bad_mode && trial.current==720, "Invalid mode cannot change state");
        trial.restart=false;
        check(!trial.recover(display::SessionResult::Failed) && trial.current==720 && !trial.restart,
              "A decoder or radio failure must not change a confirmed HDMI mode");
        trial.select(1080);trial.restart=false;
        check(!trial.recover(display::SessionResult::Failed) && trial.current==1080 && trial.pending,
              "A non-display failure is not proof that a trial mode is invalid");
        check(trial.recover(display::SessionResult::DisplayFailed) && trial.current==720 && !trial.pending,
              "A failed display trial restores the confirmed mode");
        trial.restart=false;
        check(trial.recover(display::SessionResult::DisplayFailed) && trial.current==1080,
              "A failed confirmed720 display can recover at1080");
        trial.restart=false;
        check(!trial.recover(display::SessionResult::DisplayFailed) && !trial.restart,
              "Failed1080 display recovery cannot loop");
        {
            // Screen Mode per screen: Auto unless a mode is saved for it.
            display::ModeTrial m(display::AscentMode{1080,60});
            check(m.for_screen("DOM0003",std::nullopt) && m.automatic && m.current==display::AscentMode(1080,60),
                  "A new screen with nothing saved is Auto, current kept until Auto picks");
            check(!m.for_screen("DOM0003",display::AscentMode{720,60}) && m.automatic,
                  "The same screen again changes nothing");
            m.select(display::AscentMode{720,60}); m.restart=false;
            check(m.for_screen("CPO1F41",display::AscentMode{720,120}) && !m.automatic && !m.pending &&
                  m.current==display::AscentMode(720,120) && m.confirmed==display::AscentMode(720,120),
                  "Another screen: its own saved mode, a trial on the last one dropped");
            check(m.for_screen("",display::AscentMode{1080,50}) && !m.automatic && m.current==display::AscentMode(1080,50),
                  "A screen with no ID: the one mode saved for all");
            check(m.for_screen("BAD0001",display::AscentMode{1080,120}) && m.automatic,
                  "A saved mode this receiver cannot drive: Auto");
            m.current=m.confirmed=display::AscentMode{720,60}; m.restart=false;
            check(m.recover(display::SessionResult::DisplayFailed) && m.recovered && !m.automatic &&
                  m.current==display::AscentMode(1080,60), "A display failure ends Auto and is remembered");
            check(m.for_screen("OTHER01",std::nullopt) && !m.recovered && m.automatic,
                  "A new screen starts afresh");

            // Auto's order: the VRX Pro's, within the AR9311's modes.
            const auto lists=[](std::initializer_list<display::AscentMode> l){
                return [l](display::AscentMode x){for(auto y:l) if(x==y) return true; return false;};
            };
            auto a=display::screen_auto_mode(lists({{720,60},{720,50}}));
            check(a && *a==display::AscentMode(720,60), "A 720p goggle: 720p60");
            a=display::screen_auto_mode(lists({{720,60},{1080,60},{1080,50}}));
            check(a && *a==display::AscentMode(1080,60), "1080p60 before 720p60");
            a=display::screen_auto_mode(lists({{720,100},{1080,60},{720,120}}));
            check(a && *a==display::AscentMode(720,120), "720p above 60 Hz first, the fastest");
            check(!display::screen_auto_mode(lists({})), "No listed mode: no pick");

            // An EDID that lists none of them by the standard timing.
            const auto any=[](display::AscentMode){return true;};
            auto g=display::screen_auto_guess(lists({{720,60},{720,120}}),any);
            check(g && *g==display::AscentMode(720,60), "Listed by other timings: 60 Hz before the fast ones");
            g=display::screen_auto_guess(lists({{720,60},{1080,60}}),any);
            check(g && *g==display::AscentMode(1080,60), "1080p60 where both are listed by other timings");
            g=display::screen_auto_guess(lists({}),any);
            check(g && *g==display::AscentMode(1080,60), "Nothing near either: 1080p60");
            g=display::screen_auto_guess(lists({{1080,60}}),lists({{720,60},{720,50}}));
            check(g && *g==display::AscentMode(720,60), "1080p60 past the EDID's limits: 720p60");
            check(!display::screen_auto_guess(lists({}),lists({})), "Nothing allowed: as it is");
        }
        {
            // Back held 8 s: 720p60 first, then 1080p60, in turn.
            using M=display::AscentMode;
            display::ModeTrial m(M{1080,60});
            m.for_screen("CPO1F41",std::nullopt);
            m.rescue();
            check(m.current==M(720,60) && m.confirmed==m.current && m.restart && !m.automatic && !m.pending &&
                  m.rescued && *m.rescued==m.current, "1080p60: to 720p60, kept with no trial");
            m.restart=false;
            check(!m.for_screen("CPO1F41",M{1080,60}) && m.current==M(720,60), "The same screen's next session keeps it");
            m.rescue();
            check(m.current==M(1080,60) && *m.rescued==m.current, "720p60: back to 1080p60");
            m.select(M{720,120}); m.started(1); m.rescue();
            check(m.current==M(720,60) && !m.pending && !m.tick(~uint64_t(0)), "Over a trial, which does not come back");
            check(m.for_screen("OTHER01",std::nullopt) && !m.rescued, "Another screen: not its");
            for(const M x:{M{720,50},M{720,100},M{720,120},M{1080,50},M{1080,60}})
                check(display::screen_rescue_mode(x.height,x.hz)==M(720,60), "720p60 from any other mode");
            check(display::screen_rescue_key(M{720,60})=="1280x720@60!" && display::is_screen_rescue_key("1920x1080@60!") &&
                  !display::is_screen_rescue_key("1920x1080@60") && !display::is_screen_rescue_key("1280x720@100!"),
                  "Its two keys and no other");
        }
        {
            // The screen changing under a session.
            using W=display::ScreenWatch; using D=W::Do;
            W same("AAA0001",0);
            for(uint64_t t=1000;t<60000;t+=1000) check(same.poll(true,"AAA0001",t)==D::Nothing, "The same screen: nothing");
            check(same.poll(true,"",60000)==D::Nothing, "Its EDID gone for a poll: nothing");
            check(same.poll(false,"AAA0001",61000)==D::Nothing && same.poll(false,"",62000)==D::Nothing, "Unplugged: wait");
            check(same.poll(true,"AAA0001",63000)==D::Probe, "Plugged in: what is held may be the last one's");
            check(same.poll(true,"BBB0002",64000)==D::Nothing && same.poll(true,"BBB0002",65000)==D::Changed,
                  "Another ID, twice: changed");
            check(same.poll(true,"BBB0002",66000)==D::Changed, "Said until it is acted on");
            W back("AAA0001",0);
            back.poll(false,"",1000);
            check(back.poll(true,"AAA0001",2000)==D::Probe && back.poll(true,"AAA0001",3000)==D::Nothing,
                  "The same one back: nothing to do");
            W late("",0);
            int probes=0;
            for(uint64_t t=1000;t<120000;t+=1000) probes+=late.poll(true,"",t)==D::Probe;
            check(probes==4, "No EDID at the start: asked for four times, then left alone");
            check(late.poll(true,"CCC0003",121000)==D::Nothing && late.poll(true,"CCC0003",122000)==D::Changed,
                  "And there at last: changed");
            W once("AAA0001",0);
            check(once.poll(true,"XYZ9999",1000)==D::Nothing && once.poll(true,"AAA0001",2000)==D::Nothing &&
                  once.poll(true,"XYZ9999",3000)==D::Nothing, "One odd read is not a change");
        }
        {
            // A screen that lists 720p60 and 720p50 only (a 720p goggle).
            const auto hd_only=[](display::AscentMode m){return m==display::AscentMode{720,60}||m==display::AscentMode{720,50};};
            auto start=display::screen_start_fallback(display::AscentMode{},hd_only);
            check(start && *start==display::AscentMode(720,60), "1080p60 on a 720p-only screen starts at 720p60");
            check(!display::screen_start_fallback(display::AscentMode{720,50},hd_only),
                  "A listed saved mode is kept, though another comes first in the order");
            const auto all=[](display::AscentMode){return true;};
            check(!display::screen_start_fallback(display::AscentMode{720,120},all), "A usable mode is kept");
            const auto none=[](display::AscentMode){return false;};
            check(!display::screen_start_fallback(display::AscentMode{},none),
                  "A screen with no EDID modes keeps the mode asked for");
            const auto fast_only=[](display::AscentMode m){return m==display::AscentMode{720,100}||m==display::AscentMode{720,120};};
            start=display::screen_start_fallback(display::AscentMode{},fast_only);
            check(start && *start==display::AscentMode(720,120), "Only fast 720p listed: the faster one");
            const auto fhd50=[](display::AscentMode m){return m==display::AscentMode{1080,50}||m==display::AscentMode{720,50};};
            start=display::screen_start_fallback(display::AscentMode{720,60},fhd50);
            check(start && *start==display::AscentMode(1080,50), "A 50 Hz screen: 1080p50 before 720p50");
        }

        for (const auto mode : display::ascent_modes) {
            check(mode.valid() && display::parse_ascent_mode(mode.name()) == mode,
                  "Every supported CLI mode round trips");
            check(display::AscentMode::from_id(mode.id()) == mode,
                  "Menu IDs preserve both resolution and refresh rate");
        }
        for (const auto mode : display::ascent_modes) {
            const auto timing=display::ascent_kms_mode(mode);
            check(timing.clock*1000==timing.htotal*timing.vtotal*mode.hz,
                  "CEA timings produce the requested nominal refresh rate");
            auto advertised=timing;
            advertised.flags|=DRM_MODE_FLAG_PIC_AR_16_9;
            check(display::same_ascent_timing(advertised,timing),
                  "Atomic EDID aspect metadata must not hide supported modes");
            advertised.flags|=DRM_MODE_FLAG_INTERLACE;
            check(!display::same_ascent_timing(advertised,timing),"Interlaced timings must not match");
            advertised=timing; advertised.clock=uint32_t(timing.clock/1.001+0.5);
            check(!display::same_ascent_timing(advertised,timing) && display::near_ascent_timing(advertised,timing),
                  "59.94 for 60 is near, not the same");
            advertised.flags|=DRM_MODE_FLAG_INTERLACE;
            check(!display::near_ascent_timing(advertised,timing),"Interlaced is not near");
            advertised=timing; advertised.clock=timing.clock*98/100;
            check(!display::near_ascent_timing(advertised,timing),"2% off is not near");
            advertised=timing; advertised.clock-=100;
            check(!display::same_ascent_timing(advertised,timing),"Fractional/other clocks must not match");
        }
        {
            // Reduced blanking, as small monitors list their only 1080p60; and
            // the HDZero goggles' own 720p60.3.
            drm_mode_modeinfo rb=display::ascent_kms_mode({1080,60});
            rb.clock=138500; rb.htotal=2080; rb.vtotal=1111;
            check(display::near_ascent_timing(rb,display::ascent_kms_mode({1080,60})) &&
                  !display::near_ascent_timing(rb,display::ascent_kms_mode({1080,50})) &&
                  !display::near_ascent_timing(rb,display::ascent_kms_mode({720,60})),"CVT reduced blanking 1080p60");
            drm_mode_modeinfo hdz=display::ascent_kms_mode({720,60});
            hdz.clock=74650;
            check(display::near_ascent_timing(hdz,display::ascent_kms_mode({720,60})),"720p60.3");
        }
        check(!display::AscentMode{1080,120}.valid() && !display::AscentMode{720,59}.valid(),
              "Unsupported refresh rates are rejected");
        bool bad_text=false;
        try { display::parse_ascent_mode("1280x720@120junk"); }
        catch (const std::invalid_argument&) { bad_text=true; }
        check(bad_text,"CLI mode parser rejects trailing characters");
        display::ModeTrial fast({720,120});
        fast.select({720,100}); fast.started(1000);
        check(fast.pending && fast.current.hz==100 && fast.confirmed.hz==120,
              "Refresh-only changes require confirmation");
        fast.tick(15001000);
        check(fast.current==display::AscentMode{720,120},"Timeout restores the previous refresh rate");
        fast.select({720,50}); fast.keep();
        check(fast.confirmed==display::AscentMode{720,50},"KEEP preserves the selected refresh rate");
        fast.select({1080,50}); fast.recover(display::SessionResult::DisplayFailed);
        check(fast.current==display::AscentMode{720,50},"Failed trial restores both mode dimensions");
        fast.recover(display::SessionResult::DisplayFailed);
        check(fast.current==display::AscentMode{1080,60},"Confirmed-mode recovery uses safe 1080p60");
        display::ModeTrial fifty({1080,50});
        check(fifty.recover(display::SessionResult::DisplayFailed) && fifty.current==display::AscentMode{1080,60},
              "1080p50 failure also falls back to 1080p60");

return 0;}catch(const std::exception& e){fprintf(stderr,"%s\n",e.what());return 1;}}
