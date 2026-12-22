#include "display.hpp"
#include "view.hpp"
#include "hud_view.hpp"
#include "hud_buffer.hpp"
#include <cstring>
#include <memory>
#include "ui/controller.hpp"
#include "ui/hud_theme.hpp"
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("Usage: kestrel-ui-render-tests GENERATED_1080P_ASSETS");
        lv_init();
        {
            kestrel_ui::Display display(1920, 1080, "");
            kestrel_ui::Model model;
            kestrel_ui::Controller controller(model);
            kestrel_ui::View view(controller, 1920, 1080, argv[1]);
            uint64_t now = 1000000;
            for (int frame = 0; frame < 240; ++frame) {
                now += 40000;
                auto& t = model.backend.vrx;
                t.stamp_us = now; t.connected = true; t.mcs = 1 + frame % 12;
                if (!frame) model.assume_live_video(now);
                t.cpu_temperature_x100 = (30 + frame) * 100;
                t.voltage_mv = 11000 + frame * 100; t.frequency_raw = 5800;
                t.status_frames = frame + 1;
                auto& flight = model.backend.flight;
                flight.stamp_us = now;
                flight.have_cell_v = flight.have_amps = flight.have_speed = flight.have_lq = flight.have_timer = flight.have_mode = true;
                flight.cell_v = 4.2f - (frame % 80) * 0.005f;
                flight.amps = 5 + frame % 10; flight.speed_kmh = 50 + frame % 20; flight.lq_pct = 94;
                flight.arm = (frame / 30) % 2; flight.timer_s = frame;
                std::snprintf(flight.mode, sizeof(flight.mode), "ACRO");
                model.backend.flight_version = frame + 1;
                model.menu_open = frame % 40 < 20;
                model.tab = (frame / 20) % 3;
                model.side = model.tab == 0 ? 1 : 0;
                model.stage = frame % 40 < 6 ? kestrel_ui::MenuStage::Pick : kestrel_ui::MenuStage::Browse;
                model.selected = frame % int(model.rows(now).size());
                model.theme = (frame / 30) % hud_theme_count();
                controller.tick(now); view.update(now);
                lv_tick_inc(40);
                lv_refr_now(display.lv_display());
                if (view.text_cache_bytes() > 1500 * 1024) throw std::runtime_error("Projected text cache exceeded its frame budget");
            }
            model.menu_open = true; model.side = 0; model.tab = 3; model.selected = 0;
            model.stage = kestrel_ui::MenuStage::Browse;
            controller.key(kestrel_ui::Key::Enter);
            for (int frame = 0; frame < 24; ++frame) {
                now += 40000; model.backend.vrx.stamp_us = now; model.backend.flight.stamp_us = now;
                if (frame % 4 == 0) controller.key(kestrel_ui::Key::Down);
                controller.tick(now); view.update(now); lv_tick_inc(40); lv_refr_now(display.lv_display());
            }
            controller.key(kestrel_ui::Key::Back);
            controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            // 218 since the fast figures are held 250 ms (canopy::FigureHold): the menu and themes still churn the cache.
            if (view.text_rasterizations() < 200) throw std::runtime_error("Test did not exercise changing projected text / eviction: " + std::to_string(view.text_rasterizations()));
            const auto warm = view.text_rasterizations();
            for (int i = 0; i < 4; ++i) {
                controller.tick(now); view.update(now);
                lv_obj_invalidate(lv_screen_active());
                lv_refr_now(display.lv_display());
            }
            if (view.text_rasterizations() != warm) throw std::runtime_error("Unchanged text was rasterized again");
            // Hidden picker prewarming must capture real pixels; both sides
            // must reveal the same opaque ground at the correct screen edge.
            auto check_incremental = [&]() {
                const auto incremental = display.pixels();
                lv_obj_invalidate(lv_screen_active()); lv_refr_now(display.lv_display());
                const auto first = std::mismatch(incremental.begin(), incremental.end(), display.pixels().begin(),
                    [](uint32_t a, uint32_t b) { return a == b || ((a | b) >> 24) == 0; }).first - incremental.begin();
                if (size_t(first) != incremental.size()) {
                    std::fprintf(stderr, "redraw difference side=%d stage=%d animating=%d xy=%ld,%ld before=%08x after=%08x\n",
                                 model.side, int(model.stage), view.animating(), long(first % 1920), long(first / 1920),
                                 incremental[first], display.pixels()[first]);
                    throw std::runtime_error("Incremental menu reveal differs from a complete redraw");
                }
            };
            for (int side : {0, 1}) {
                model.menu_open = false; model.stage = kestrel_ui::MenuStage::Pick;
                for (int i = 0; i < 8; ++i) {
                    now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                }
                model.menu_open = true; model.side = side; model.stage = kestrel_ui::MenuStage::Pick;
                now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                const auto captured = view.menu_snapshots();
                if (!captured) throw std::runtime_error("Hidden picker did not prepare a menu snapshot");
                controller.key(kestrel_ui::Key::Enter);
                now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                const auto prepared = view.menu_snapshots();
                now += 40000; ++model.backend.vrx.cpu_temperature_x100;
                controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                check_incremental();
                if (view.menu_snapshots() != prepared) throw std::runtime_error("Moving blade rebuilt its snapshot for telemetry");
                // Original panels are translucent and grow from the folded
                // canopy bounds. Check compositing, not an opaque flat color.
                const int x = side ? 1915 : 4;
                if (!(display.pixels()[size_t(900) * 1920 + x] >> 24))
                    throw std::runtime_error("Blade did not cover its screen edge");
                for (int i = 0; i < 8; ++i) {
                    now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                    check_incremental();
                }
                const auto closing = view.menu_snapshots();
                controller.key(kestrel_ui::Key::Back);
                now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                if (view.menu_snapshots() != closing) throw std::runtime_error("Closing blade replaced its outgoing snapshot");
                check_incremental();
                for (int i = 0; i < 16; ++i) {
                    now += 20000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                    check_incremental();
                }
                // Link-loss animation may still be running independently.
            }
            // A high-rate MSP feed must not rebuild a large SERIAL snapshot at
            // every packet. Passive values are sampled; keys remain immediate.
            // The counters show only with a link ("--" without one).
            model.menu_open = true; model.side = 1; model.tab = 7; model.stage = kestrel_ui::MenuStage::Browse;
            model.backend.vrx.connected = true; model.backend.vrx.mcs = 5;
            model.assume_live_video(now);
            for (int i = 0; i < 16; ++i) {
                now += 20000; model.backend.vrx.stamp_us = now; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            }
            const auto serial_warm = view.menu_snapshots();
            for (int i = 0; i < 50; ++i) {
                now += 20000; model.backend.vrx.stamp_us = now;
                model.backend.serial.stamp_us = now; ++model.backend.serial.frames; model.backend.serial.bytes += 34;
                controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            }
            if (view.menu_snapshots() - serial_warm > 5 || view.menu_snapshots() == serial_warm)
                throw std::runtime_error("SERIAL counters did not refresh at a bounded rate");
            const auto before_key = view.menu_snapshots();
            controller.key(kestrel_ui::Key::Down);
            now += 20000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            if (view.menu_snapshots() == before_key) throw std::runtime_error("Serial snapshot throttling delayed a navigation key");
            // AIR UNIT > CAPABILITIES: a long list wraps onto lines under its
            // heading, as on the VRX Pro, and selecting it scrolls it into view
            // (KESTREL_SHOT: the frame, to look at).
            model.side = 1; model.tab = 6; model.stage = kestrel_ui::MenuStage::Browse;
            model.backend.air_info = {{"model", "Ascent Lite"}, {"os", "fpvOS 2026.12"}, {"ver", "1.4.2"}, {"proto", "7"},
                                      {"radio", "0.9"}, {"radiofw", "open8030"}, {"kernel", "4.9.84"}, {"sensor", "SC231AI"},
                                      {"caps", "Radio Clock, Live TX Power, Auto Hop, IMU Samples, Tricks, Anti-Flicker, "
                                               "Max Exposure, Camera Modes, Stream Recording, Analog Passthrough"}};
            {
                const auto rows = model.rows(now);
                int caps = -1;
                for (int i = 0; i < int(rows.size()); ++i) if (rows[i].id == "caps") caps = i;
                if (caps < 0) throw std::runtime_error("AIR UNIT has no Capabilities row");
                model.selected = caps;
            }
            for (int i = 0; i < 12; ++i) {
                now += 20000; model.backend.vrx.stamp_us = now; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            }
            if (const char* shot = std::getenv("KESTREL_SHOT")) display.dump(shot);
            // Exercise the actual right-wing gauge with RSSI-only telemetry.
            // Keep its source/label fixed so a pixel change proves that the
            // filled rung changed, rather than just the caption.
            model.menu_open = false; model.stage = kestrel_ui::MenuStage::Pick;
            model.backend.flight.have_lq = false; model.backend.flight.have_rssi = true; model.backend.flight.rssi_pct = 0;
            for (int i = 0; i < 30; ++i) {
                now += 20000; model.backend.vrx.stamp_us = now; model.backend.flight.stamp_us = now;
                controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            }
            // Take a settled reference, independently of the preceding link
            // acquisition/menu damage, before comparing the RSSI rung itself.
            lv_obj_invalidate(lv_screen_active()); lv_refr_now(display.lv_display());
            kestrel_ui::FontAtlas font(std::string(argv[1]) + "/canopy-font.kuf");
            const auto frame = canopy::screen_frame(1920, 1080);
            const float label = std::max(font.advance("RC RSSI"), font.advance("VIDEO")) *
                canopy::kTextLabel / (canopy::kTextCellHeight * frame.UX);
            const float start = 14 + label + 12;
            const float pitch = (271 - start) / (20 * (1 - 0.32f / 2));
            float cursor = start;
            for (int i = 0; i < 2; ++i) cursor += pitch * (1 - 0.32f * i / 19);
            const float factor = 1 - 0.32f * 2 / 19;
            const auto point = canopy::project(1920, 1080, false, cursor + pitch * factor * 5 / 13, 525 - 4.5f * factor);
            const size_t pixel = size_t(std::lround(point.y)) * 1920 + size_t(std::lround(point.x));
            const auto empty_rung = display.pixels()[pixel];
            model.backend.flight.rssi_pct = 45; ++model.backend.flight_version;
            now += 300000; model.backend.vrx.stamp_us = model.backend.flight.stamp_us = now;   // past the 250 ms hold (canopy::FigureHold)
            controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            if (display.pixels()[pixel] == empty_rung) throw std::runtime_error("RSSI-only telemetry did not fill the RC gauge");
            model.backend.flight.rssi_pct = 0; ++model.backend.flight_version;
            now += 300000; model.backend.vrx.stamp_us = model.backend.flight.stamp_us = now;
            controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            if (display.pixels()[pixel] != empty_rung) throw std::runtime_error("RC gauge did not empty when RSSI fell to zero");
            // Static idle assets must survive theme changes and menu motion
            // without stale regions when the live video disappears.
            model.backend.vrx.connected = false;
            model.backend.media.video_monitored = true;
            model.backend.media.video_stamp_us = 0;
            for (int theme = 0; theme < hud_theme_count(); ++theme) {
                model.theme = theme; model.menu_open = true; model.side = theme % 2;
                model.stage = kestrel_ui::MenuStage::Browse;
                for (int i = 0; i < 8; ++i) {
                    now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                    check_incremental();
                }
                model.stage = kestrel_ui::MenuStage::Pick;
                for (int i = 0; i < 8; ++i) {
                    now += 40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                    check_incremental();
                }
            }
            model.clock=4;
            model.menu_open=true; model.stage=kestrel_ui::MenuStage::Browse; model.side=1; model.tab=1;
            model.backend.channels.readings={{5780,-89,-70,true,"OK"},{5800,-95,-92,true,"OK"},{5820,-75,-74,false,"NOT ALLOWED"}};
            model.backend.channels.current_mhz=5800; model.backend.channels.fresh=true;
            for(bool open:{true,false,true,false}) {
                model.channel_open=open; ++model.menu_version;
                for(int i=0;i<8;++i) {
                    now+=40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display()); check_incremental();
                }
            }
            model.clock=0; model.menu_open=false;
            for(int i=0;i<20;++i) {
                now+=40000; controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            }
            const auto idle_presentations=display.presentations;
            for(int i=0;i<60;++i) {now+=16667;controller.tick(now);view.update(now);lv_refr_now(display.lv_display());}
            if(display.presentations!=idle_presentations) throw std::runtime_error("Static idle rerendered without a content change");
            if(view.betaflight_available()) {
                model.bf_osd=true;model.backend.serial.stamp_us=now;
                const auto empty=display.pixels();
                model.backend.bf_grid[10*53+26]='A';model.backend.bf_grid[10*53+27]=6;
                view.update(now);lv_refr_now(display.lv_display());check_incremental();
                if(display.pixels()==empty) throw std::runtime_error("Betaflight characters did not render");
                model.backend.bf_grid.fill(0);view.update(now);lv_refr_now(display.lv_display());check_incremental();
                if(display.pixels()!=empty) throw std::runtime_error("Betaflight clear left stale glyph pixels");
            }
            model.dynamic=2;model.backend.vrx.connected=true;model.backend.vrx.mcs=5;model.assume_live_video(now);
            for(int i=0;i<24;++i) {
                now+=16667;model.backend.vrx.stamp_us=now;
                model.backend.hud_dx=.04f*std::sin(i*.3f);model.backend.hud_dy=.02f*std::cos(i*.3f);model.backend.hud_bank=.03f*std::sin(i*.3f);
                controller.tick(now);view.update(now);lv_refr_now(display.lv_display());check_incremental();
            }
            // Translation must damage both old and new bounds, independently
            // of the bank telemetry exercised above. Compare with full redraw.
            for(int i=0;i<24;++i) {
                now+=16667;model.backend.vrx.stamp_us=now;
                model.backend.hud_dx=.12f*std::sin(i*.3f);
                model.backend.hud_dy=.06f*std::cos(i*.3f);
                model.backend.hud_bank=0;
                controller.tick(now);view.update(now);lv_refr_now(display.lv_display());check_incremental();
            }
            model.dynamic=0;view.update(now);lv_refr_now(display.lv_display());check_incremental();
            const auto unscaled=display.pixels();
            model.ui_scale=15;view.update(now);lv_refr_now(display.lv_display());check_incremental();
            if(display.pixels()==unscaled) throw std::runtime_error("UI scale did not resize HUD text");
            model.ui_scale=10;view.update(now);lv_refr_now(display.lv_display());check_incremental();
            // ...and the whole canopy with it, not only its type: the left
            // wing's height over the bottom of the screen, against no HUD.
            auto wing_height=[&](int scale) {
                model.ui_scale=scale;view.update(now);lv_refr_now(display.lv_display());check_incremental();
                const auto with=display.pixels();
                model.show_hud=false;view.update(now);lv_refr_now(display.lv_display());
                const auto without=display.pixels();
                model.show_hud=true;view.update(now);lv_refr_now(display.lv_display());check_incremental();
                int top=1080;
                for(int y=0;y<1080 && top==1080;++y) for(int x=0;x<900;++x)
                    if(with[size_t(y)*1920+x]!=without[size_t(y)*1920+x]) {top=y;break;}
                return 1080-top;
            };
            const int wing_1x=wing_height(10),wing_2x=wing_height(20),wing_half=wing_height(5);
            std::printf("left wing height: %d px at 0.5x, %d at 1.0x, %d at 2.0x\n",wing_half,wing_1x,wing_2x);
            if(wing_2x<wing_1x*16/10 || wing_half>wing_1x*7/10 || wing_half<wing_1x/4)
                throw std::runtime_error("UI Scaling did not scale the HUD wings with their text");
            for(int scale:{5,10,20}) {
                model.ui_scale=scale;view.update(now);
                const auto band=view.picker_band();
                if(band.y1<0 || band.y2>=1080 || band.y2-band.y1<int(40*scale/10.0f))
                    throw std::runtime_error("Picker labels' band is off screen or collapsed");
            }
            // An unfolded blade moves the wordmark and "Ready" aside, toward
            // the other side (the VRX Pro's draw_idle_title), and back after.
            // From the idle screen at rest, at 1.0x.
            model.ui_scale=10;model.menu_open=false;model.stage=kestrel_ui::MenuStage::Pick;
            for(int i=0;i<60;++i) {now+=16667;view.update(now);lv_refr_now(display.lv_display());}
            const auto idle_before=display.pixels();
            for(int side:{0,1}) {
                model.menu_open=true;model.side=side;model.tab=side?7:3;model.stage=kestrel_ui::MenuStage::Browse;++model.menu_version;
                for(int i=0;i<40;++i) {now+=16667;view.update(now);lv_refr_now(display.lv_display());}
                std::printf("wordmark moved %d px with the %s blade\n",view.title_dx(),side?"right":"left");
                if(view.title_dx()!=(side?-326:326)) throw std::runtime_error("An unfolded blade did not move the wordmark aside");
                model.menu_open=false;model.stage=kestrel_ui::MenuStage::Pick;
                for(int i=0;i<40;++i) {now+=16667;view.update(now);lv_refr_now(display.lv_display());}
                if(view.title_dx()!=0) throw std::runtime_error("The wordmark did not come back when the blade folded");
                const auto after=display.pixels();
                // The wordmark's band only: the screen-edge glow fades on its own clock.
                int worst=0;
                for(size_t i=380*1920;i<600*1920;++i) for(int s:{0,8,16})
                    worst=std::max(worst,std::abs(int((after[i]>>s)&255)-int((idle_before[i]>>s)&255)));
                if(worst>3) { std::printf("the wordmark's band differs by %d after it came back\n",worst);
                    throw std::runtime_error("The idle picture was not the same once the wordmark came back"); }
            }
            model.ui_scale=10;view.update(now);lv_refr_now(display.lv_display());check_incremental();
            // UI Scaling also changes the open menu's typography and spacing.
            // Measure the selected row, rather than merely checking for any
            // changed pixels (the scale value itself would satisfy that).
            model.theme=0;model.menu_open=true;model.side=0;model.tab=2;model.selected=0;
            model.stage=kestrel_ui::MenuStage::Browse;
            auto menu_row_height=[&](int scale) {
                model.ui_scale=scale;++model.menu_version;
                for(int i=0;i<20;++i) {now+=20000;controller.tick(now);view.update(now);lv_refr_now(display.lv_display());}
                check_incremental();
                int first=1080,last=-1;
                for(int y=100;y<400;++y) {
                    const auto pixel=display.pixels()[y*1920+300];
                    if(((pixel>>16)&255)>150 && ((pixel>>8)&255)>240 && (pixel&255)<25) {
                        first=std::min(first,y);last=y;
                    }
                }
                if(last<first)throw std::runtime_error("Selected menu row was not rendered");
                return last-first+1;
            };
            const auto normal_row=menu_row_height(10),small_row=menu_row_height(8);
            if(small_row>=normal_row || normal_row-small_row<8)throw std::runtime_error("UI Scaling did not resize menu row spacing");
            if(menu_row_height(10)!=normal_row)throw std::runtime_error("Restoring UI Scaling left stale menu geometry");
            // Compare patched row snapshots against a genuinely rebuilt menu,
            // not just a redraw of the same cached image. Theme round-trips
            // force fresh snapshots while preserving layout and content.
            for(int side:{0,1}) for(int tab:(side?std::vector<int>{1,7}:std::vector<int>{2,3})) {
                model.side=side;model.tab=tab;model.selected=0;model.ui_scale=10;
                for(int i=0;i<10;++i){now+=40000;controller.tick(now);view.update(now);lv_refr_now(display.lv_display());}
                for(int row=0;row<int(model.rows(now).size());++row) {
                    model.selected=row;++model.menu_version;
                    view.update(now);lv_refr_now(display.lv_display());check_incremental();
                    const auto patched=display.pixels();
                    model.theme=1;++model.menu_version;view.update(now);lv_refr_now(display.lv_display());
                    model.theme=0;++model.menu_version;view.update(now);lv_refr_now(display.lv_display());
                    if(patched!=display.pixels()) {
                        const auto pos=std::mismatch(patched.begin(),patched.end(),display.pixels().begin()).first-patched.begin();
                        std::fprintf(stderr,"snapshot mismatch side=%d tab=%d row=%d xy=%ld,%ld\n",side,tab,row,long(pos%1920),long(pos/1920));
                        throw std::runtime_error("Patched menu snapshot differs from a fresh capture");
                    }
                }
            }
            const auto settled_menu=display.presentations;
            ++model.menu_version;view.update(now);lv_refr_now(display.lv_display());
            if(display.presentations!=settled_menu)throw std::runtime_error("Unchanged menu version caused a redundant redraw");
            model.backend.recordings={{"recording_20260101_123456.mp4",12345678},{"another.mp4",4000000}};
            auto recorded_hud=std::make_shared<kestrel_ui::HudData>(controller.hud_data(now,true));
            recorded_hud->panels[0].content.figures[0].value="16.40";
            model.backend.playback_hud=recorded_hud;
            for(auto scene:{kestrel_ui::SceneMode::GalleryBrowse,kestrel_ui::SceneMode::GalleryPlayback,kestrel_ui::SceneMode::GalleryBrowse,kestrel_ui::SceneMode::Live}) {
                controller.set_scene(scene);
                for(int i=0;i<20;++i) {
                    now+=20000;controller.tick(now);view.update(now);lv_refr_now(display.lv_display());check_incremental();
                }
            }
            controller.set_scene(kestrel_ui::SceneMode::GalleryPlayback);model.dynamic=1;
            for(int i=0;i<12;++i) {
                model.backend.playback_dx=float(i%4)*.005f;model.backend.playback_bank=float(i%3)*.002f;
                model.backend.playback_warning=i>6?1:0;
                if(i==4 || i==7)controller.key(kestrel_ui::Key::Up);
                now+=20000;controller.tick(now);view.update(now);lv_refr_now(display.lv_display());check_incremental();
            }
            controller.set_scene(kestrel_ui::SceneMode::Live);model.backend.playback_hud.reset();
            model.menu_open=false; model.show_hud=true;
            model.link_edge_warning=false; model.clock=0; model.dynamic=0;
            model.backend.media.recording=false; model.backend.vrx.mcs=8;
            auto draw=[&] {
                now+=20000; model.backend.vrx.stamp_us=now;
                controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
            };
            for(int i=0;i<120;++i) draw();
            auto red_count=[&](int x0,int y0,int x1,int y1) {
                int count=0;
                for(int y=y0;y<y1;++y) for(int x=x0;x<x1;++x) {
                    auto pixel=display.pixels()[y*1920+x];
                    const int r=(pixel>>16)&255,g=(pixel>>8)&255;
                    if((pixel>>24)>80 && r>150 && r>g*2) ++count;
                }
                return count;
            };
            const int before=red_count(0,600,700,820), low_before=red_count(640,1020,1280,1080);
            model.backend.media.recording=true; model.backend.media.recording_id="pixel-test";
            draw();
            if(red_count(0,600,700,820)<before+20)throw std::runtime_error("REC missing from the canopy's ARM line");
            if(red_count(640,1020,1280,1080)>low_before+10)throw std::runtime_error("REC still drawn at the bottom centre");
            check_incremental();
            const int whole=red_count(0,600,700,820);
            model.backend.media.recording_direct=true; draw();
            const int hollow=red_count(0,600,700,820);
            if(hollow<before+10 || hollow>=whole-10)throw std::runtime_error("REC's dot is not hollow for the stream as it comes");
            check_incremental();
            model.backend.media.recording_direct=false;
            model.show_hud=false; draw();
            if(red_count(650,0,1270,90)>10)throw std::runtime_error("REC drawn at the top");
            check_incremental();
            model.backend.media.recording=false; draw();
            if(red_count(650,0,1270,90))throw std::runtime_error("Stopped recording left stale REC badge");
            const auto stable=display.presentations;
            draw();
            if(display.presentations!=stable)throw std::runtime_error("Static hidden HUD caused unnecessary redraw");
            // Red's breath, two seconds at 60 fps: the glow repaints only when
            // its applied opacity changes, so count those and what they flush.
            {
                controller.set_scene(kestrel_ui::SceneMode::GalleryPlayback);
                model.show_hud=true; model.menu_open=false; model.link_edge_warning=true;
                model.backend.playback_warning=2; model.playback_hud_enabled=true;
                model.backend.playback_hud=std::make_shared<kestrel_ui::HudData>(controller.hud_data(now,true));
                uint64_t replay_us=1000000;
                auto frame=[&] {
                    now+=16667; replay_us+=16667; model.backend.playback_position_us=replay_us;
                    controller.tick(now); view.update(now); lv_refr_now(display.lv_display());
                };
                for(int i=0;i<90;++i) frame();   // the fade in (0.4 s or so) done
                const auto flushes0=display.flushes; const auto bytes0=display.bytes_written;
                int changes=0, last=view.edge_opacity(), lo=last, hi=last;
                for(int i=0;i<120;++i) {
                    frame();
                    const int o=view.edge_opacity();
                    if(o!=last) ++changes;
                    last=o; lo=std::min(lo,o); hi=std::max(hi,o);
                }
                std::printf("red breath, 2 s at 60 fps: opacity %d..%d, %d changes, %llu flushes, %.1f MB written\n",
                            lo,hi,changes,(unsigned long long)(display.flushes-flushes0),(display.bytes_written-bytes0)/1e6);
                if(hi<150) throw std::runtime_error("The red glow was not drawn in the replay");
                if(changes>60) throw std::runtime_error("The red breath changed too often");
                // Amber breathes too, over the same range.
                model.backend.playback_warning=0; for(int i=0;i<60;++i) frame();
                model.backend.playback_warning=1; for(int i=0;i<30;++i) frame();
                int amber_lo=255, amber_hi=0, amber_changes=0; last=view.edge_opacity();
                for(int i=0;i<120;++i) {
                    frame(); const int o=view.edge_opacity();
                    if(o!=last) ++amber_changes;
                    last=o; amber_lo=std::min(amber_lo,o); amber_hi=std::max(amber_hi,o);
                }
                std::printf("amber breath, 2 s at 60 fps: opacity %d..%d, %d changes\n",amber_lo,amber_hi,amber_changes);
                if(amber_hi-amber_lo<50 || amber_changes>60) throw std::runtime_error("Amber did not breathe as red does");
                model.backend.playback_warning=0; model.link_edge_warning=false;
                for(int i=0;i<60;++i) frame();
            }
            {
                // The renderer's two slots, drawn alternately: a region unchanged
                // since two frames ago is kept, one only the other slot has is
                // copied (ui_lvgl/slot_regions.hpp). Every slot must still hold
                // exactly what a full draw of the same frame gives - here a fresh
                // buffer every frame, so the reference draws everything.
                kestrel_ui::HudView live(1920, 1080, argv[1]), fresh(1920, 1080, argv[1]);
                kestrel_ui::HudBuffer buffer(live.layout());
                std::unique_ptr<kestrel_ui::HudBuffer> reference[2];
                auto base = controller.hud_data(now);
                base.enabled = true; base.show_status = true; base.status = "TEST";
                for (auto& panel : base.panels) { panel.visible = true; panel.fresh = true; panel.state_opacity = 1; }
                const char* left[]  = {"ACRO", "ACRO", "ANGLE", "ACRO", "ACRO", "HORIZON", "HORIZON", "ACRO", "ACRO", "ACRO"};
                const char* right[] = {"MCS 1", "MCS 2", "MCS 1", "MCS 1", "MCS 2", "MCS 2", "MCS 1", "MCS 1", "MCS 3", "MCS 1"};
                unsigned kept = 0;
                for (int f = 0; f < 10; ++f) {
                    auto d = base;
                    d.panels[0].state = left[f]; d.panels[1].state = right[f];
                    if (f == 7) d.status = "OTHER";
                    const uint32_t slot = uint32_t(f % 2);
                    live.render(d, buffer, slot);
                    kept += __builtin_popcount(live.reused_regions());
                    auto& ref = reference[f % 2];
                    ref = std::make_unique<kestrel_ui::HudBuffer>(fresh.layout());   // a new buffer: drawn whole
                    fresh.render(d, *ref, 0);
                    for (size_t i = 0; i < live.layout().regions.size(); ++i)
                        if (std::memcmp(buffer.region(slot, i), ref->region(0, i), live.layout().regions[i].bytes()))
                            throw std::runtime_error("HUD frame " + std::to_string(f) + " region " + std::to_string(i) +
                                                     ": kept or copied pixels differ from a full draw");
                }
                if (!kept) throw std::runtime_error("No HUD region was ever reused across slots");
                std::printf("HUD slots: 10 frames, both slots match a full draw, %u regions without damage\n", kept);
            }
            std::printf("PASS: 240 frames, menu motion/tabs/themes, text LRU lifetime, stable-cache reuse, channel/clock damage, static idle; bytes=%zu rasters=%llu\n",
                        view.text_cache_bytes(), (unsigned long long)view.text_rasterizations());
        }
        lv_deinit();
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
