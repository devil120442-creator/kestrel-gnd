#include "ui/model.hpp"

#include "ui/hud_theme.hpp"
#include "ui/canopy.hpp"
#include "font_atlas.hpp"
#include "canopy_wedge.hpp"
#include "input.hpp"
#include "slot_regions.hpp"
#include "ui/preferences.hpp"
#include "ui/frame_cadence.hpp"
#include "utils/math_utils.hpp"
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <sstream>
#include <fstream>
#include <cstdlib>
#include <unistd.h>

namespace {
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void le32(std::vector<uint8_t>& out, size_t offset, int32_t value) {
    for (size_t i = 0; i < 4; ++i) out[offset + i] = uint8_t(uint32_t(value) >> (i * 8));
}
canopy::Point gles_projection(int width, int height, bool left, float x, float y) {
    // Independently exercise the legacy OSD's full matrix chain. This catches
    // incorrect software yaw/slant/pivot or screen-y conventions without GL.
    constexpr float depth = 3.2f;
    const float fh = std::tan(0.785f / 2) * depth, fw = fh * width / height;
    const auto f = canopy::canopy_frame(fw, fh, 0.02f, 1, depth);
    math::Mat4 projection, view, vp, model, neg{}, pos{}, rotation, a, b, m, mvp;
    math::perspective(projection, 0.785f, float(width) / height, 0.1f, 100);
    math::lookAt(view, {0, 0, depth}, {0, 0, 0}, {0, 1, 0});
    math::multiply(vp, view, projection);
    math::rotateY(model, left ? 0.26f : -0.26f);
    neg[0] = neg[5] = neg[10] = neg[15] = 1;
    pos[0] = pos[5] = pos[10] = pos[15] = 1;
    pos[12] = left ? f.LXo(56) : f.RXo(56); pos[13] = f.MY(502);
    neg[12] = -pos[12]; neg[13] = -pos[13];
    math::rotateZ(rotation, left ? canopy::kSlantRad : -canopy::kSlantRad);
    math::multiply(a, neg, rotation); math::multiply(b, a, pos);
    math::multiply(m, b, model); math::multiply(mvp, m, vp);
    const float px = left ? f.LXo(x) : f.RXo(x), py = f.MY(y);
    const float cx = mvp[0] * px + mvp[4] * py + mvp[12];
    const float cy = mvp[1] * px + mvp[5] * py + mvp[13];
    const float cw = mvp[3] * px + mvp[7] * py + mvp[15];
    return {width * (0.5f + 0.5f * cx / cw), height * (0.5f - 0.5f * cy / cw)};
}
}
int main(int argc, char** argv) {
    using namespace kestrel_ui;
    try {
        {
            // The HUD's two slots: a region unchanged since two frames ago is
            // already in the slot drawn now (no copy), one only the other
            // slot has is copied, and only then is its damage known to be none.
            using P = SlotRegions::Plan;
            SlotRegions s; s.reset(2);
            const SlotRegions::Key a{1}, b{2};
            check(s.plan(0, -1, 0, a) == P::Draw, "A fresh buffer is drawn");
            s.hold(0, 0, a); s.hold(0, 1, a);
            check(s.plan(1, 0, 0, a) == P::Copy && !s.unchanged(-1, 0, a) && s.unchanged(0, 0, a),
                  "The other slot's unchanged region is copied, with no damage");
            s.hold(1, 0, a);
            check(s.plan(1, 0, 1, b) == P::Draw, "A changed region is drawn");
            s.hold(1, 1, b);
            check(s.plan(0, 1, 0, a) == P::Kept && s.unchanged(1, 0, a),
                  "Back in slot 0, the region two frames old is kept as it is");
            check(s.plan(0, 1, 1, b) == P::Copy, "The region changed in slot 1 is copied back");
            check(s.plan(0, 1, 1, a) == P::Kept && !s.unchanged(1, 1, a),
                  "A to B to A: slot 0 still holds A, but the frame before showed B: its damage is compared");
            s.forget(0, 1);
            check(s.plan(0, 1, 1, a) == P::Draw, "A region whose drawing failed is drawn again");
            check(s.plan(2, 0, 0, a) == P::Draw && s.plan(0, 1, 0, {}) == P::Draw, "No third slot, no empty key reused");
            s.reset(2);
            check(s.plan(0, 1, 0, a) == P::Draw, "A new buffer forgets both slots");
        }
        {
            // The glow's breath moves in steps (canopy::kEdgePulseSteps): few
            // repaints, within one step of the smooth curve, a pure function of t.
            const float quantum = 1.0f / canopy::kEdgePulseSteps;
            int changes = 0, applied_changes = 0, smooth_changes = 0; float last = -1, last_smooth = -1; int last_opacity = -1;
            for (uint64_t t = 0; t < 2000000; t += 16667) {
                const float v = canopy::edge_pulse(t);
                const float smooth = 0.65f + 0.35f * (0.5f + 0.5f * std::sin(float(t) / 1e6f * 7.54f));
                check(std::fabs(v - smooth) <= quantum / 2 + 1e-4f, "The breath stays within half a step of the smooth curve");
                check(canopy::edge_pulse(t) == v && canopy::edge_pulse(t + 10000000ULL) == v, "The breath is a pure function of time");
                if (smooth != last_smooth) ++smooth_changes;
                last_smooth = smooth;
                if (v != last) ++changes;
                last = v;
                const int o = int(255 * 0.75f * v);   // edge_rail::kStrength
                if (o != last_opacity) ++applied_changes;
                last_opacity = o;
            }
            std::printf("red breath over 2 s at 60 fps: %d changes of 120 frames (%d unquantized)\n", changes, smooth_changes);
            check(changes <= 60 && applied_changes <= 60, "Red's breath changes at most 60 times in two seconds");
            check(quantum * 255 * 0.75f <= 8.1f, "A step is at most 8 of 255 of the glow's opacity");
            // Amber breathes from its start; red after it carries on, no jump.
            canopy::EdgeBreath b;
            b.at(0, 1000000);
            check(b.at(1, 5000000) == canopy::edge_pulse(0), "An amber warning starts the breath at its start");
            check(b.at(2, 5300000) == canopy::edge_pulse(300000), "Amber turning red carries the breath on");
            b.at(0, 6000000);
            check(b.at(2, 9000000) == canopy::edge_pulse(0), "A new warning starts the breath again");
        }
        check(next_frame_deadline(1000, 1090, 100) == 1100, "Small render/poll jitter does not move cadence phase");
        check(next_frame_deadline(1000, 1100, 100) == 1200, "A missed exact deadline is skipped, not retried");
        check(next_frame_deadline(1000, 1435, 100) == 1500, "Long overruns skip stale animation poses");
        {
            // Arming closes the menu: only an arming seen (disarmed, then armed).
            Model m; Controller c(m); auto& b = m.backend; const uint64_t t0 = 10000000;
            c.open_menu(); b.flight.stamp_us = t0; b.flight.arm = 1; c.tick(t0);
            check(m.menu_open && !c.take_arming(), "Armed at start (a trial's restart): no arming, the menu stays");
            b.flight.arm = 0; b.flight.stamp_us = t0 + 100000; c.tick(t0 + 100000);
            b.flight.arm = 1; b.flight.stamp_us = t0 + 200000; c.tick(t0 + 200000);
            check(!m.menu_open && c.take_arming() && !c.take_arming(), "Disarmed then armed closes the menu, one arming");
            c.open_menu(); c.tick(t0 + 300000);
            check(m.menu_open && c.armed(t0 + 300000), "The menu opens while armed (bench)");
            c.tick(t0 + 3000000);                       // the FC quiet: not known
            check(c.arm_state(t0 + 3000000) == -1, "Arm state unknown after 2 s without the FC");
            b.flight.stamp_us = t0 + 3100000; c.tick(t0 + 3100000);
            check(m.menu_open && !c.take_arming(), "Armed again after the FC went quiet: no arming");
        }
        {
            // Arming also closes the channel page and ends gallery playback.
            Model m; Controller c(m); auto& b = m.backend; const uint64_t t0 = 10000000;
            std::string asked; c.apply_receiver = [&](const std::string& id, int) { asked = id; return std::string(); };
            b.flight.arm = 0; b.flight.stamp_us = t0; c.tick(t0);
            c.open_menu(); m.channel_open = true;
            b.flight.arm = 1; b.flight.stamp_us = t0 + 100000; c.tick(t0 + 100000);
            check(!m.channel_open && !m.menu_open, "Arming closes the channel page with its menu");
            b.flight.arm = 0; b.flight.stamp_us = t0 + 200000; c.tick(t0 + 200000);
            c.set_scene(SceneMode::GalleryPlayback);
            b.flight.arm = 1; b.flight.stamp_us = t0 + 300000; c.tick(t0 + 300000);
            check(m.scene == SceneMode::Live && asked == "playback_stop", "Arming stops playback and shows the live video");
            b.flight.arm = 0; b.flight.stamp_us = t0 + 400000; c.tick(t0 + 400000);
            c.set_scene(SceneMode::GalleryBrowse); asked.clear();
            b.flight.arm = 1; b.flight.stamp_us = t0 + 500000; c.tick(t0 + 500000);
            check(m.scene == SceneMode::Live && asked.empty(), "Arming leaves the gallery list");
        }
        Telemetry t;
        t.stamp_us = 1000000; t.connected = true; t.mcs = -1;
        t.voltage_mv = 11512; t.cpu_temperature_x100 = 4889;
        check(!t.fresh(3000000) && !t.fresh(999999), "Telemetry freshness bounds");
        {
            // The receiver's own temperature: on its own stamp, link or none.
            Model local; local.backend.vrx.cpu_temperature_x100 = 5300; local.backend.vrx.local_stamp_us = 1000000;
            Controller lc(local);
            const auto shown = canopy::row_text(lc.hud_data(2000000, false).panels[0].content.rows[1]);
            check(shown.find("53C") != std::string::npos, "VRX temperature shown without a link");
            check(canopy::row_text(lc.hud_data(7000000, false).panels[0].content.rows[1]).find("--C") != std::string::npos,
                  "VRX temperature stale 5 s after its last reading");
            // Its own TX power after it, as on the VRX Pro; nothing until the radio says it.
            check(canopy::row_text(lc.hud_data(2000000, false).panels[0].content.rows[1]).find("mW") == std::string::npos, "VRX power before it is known");
            local.backend.link.gnd_live_dbm = 11;
            check(canopy::row_text(lc.hud_data(2000000, false).panels[0].content.rows[1]).find("25mW") != std::string::npos, "VRX TX power shown");
        }
        {
            // The receiver's supply warning, by its pack: Battery Type and Battery Cells.
            Model local; local.backend.vrx.local_stamp_us = 1000000;
            Controller lc(local);
            auto alert = [&](int mv, int battery, int cells) {
                local.backend.vrx.voltage_mv = mv; local.battery = battery; local.battery_cells = cells;
                return lc.hud_data(2000000, false).panels[0].content.rows[1].parts.back().alert;
            };
            check(alert(6968, 0, 0) == 1 && alert(6968, 1, 0) == 0, "2S at 3.48 V a cell: amber for LiPo, none for Li-ion");
            check(alert(6400, 1, 2) == 1 && alert(6100, 1, 2) == 2, "2S Li-ion: amber at 3.2 V a cell, red at 3.05 V");
            check(alert(12300, 1, 0) == 0 && alert(12300, 1, 4) == 2, "A flat 4S Li-ion reads healthy as AUTO (3S), red when set to 4S");
            check(alert(3250, 0, 1) == 2 && alert(3250, 1, 1) == 1, "1S only when set");
            local.backend.vrx.voltage_mv = 6560; local.battery = 1; local.battery_cells = 2; local.voltage_offset_mv = 900;
            const auto cal = lc.hud_data(2000000, false);
            check(cal.panels[0].content.rows[1].parts.back().alert == 0 && canopy::row_text(cal.panels[0].content.rows[1]).find("7.5V") != std::string::npos,
                  "Voltage offset applies to supply alert and canopy voltage");
            auto rv = std::find_if(cal.metrics.begin(), cal.metrics.end(), [](const HudMetric& x) { return x.id == HudMetricId::ReceiverVoltage; });
            check(rv != cal.metrics.end() && rv->valid && rv->value == "7.46", "Voltage offset applies to ReceiverVoltage metric");
        }
        {
            // Armed colours both canopies' rules (the right one too, as on the
            // VRX Pro); disarmed or not known, neither. Gone stale, the last
            // state stays (dimmed by p.fresh), as the VRX Pro draws it.
            Model armed; Controller ac(armed);
            armed.backend.flight.stamp_us = 1000000; armed.backend.flight.arm = 1;
            auto d = ac.hud_data(1500000, false);
            check(d.panels[0].armed && d.panels[1].armed, "Armed: both canopies armed");
            check(d.panels[0].state == "ARMED" && d.panels[1].state.empty(), "Only the left canopy says ARMED");
            armed.backend.flight.arm = 0; d = ac.hud_data(1500000, false);
            check(!d.panels[0].armed && !d.panels[1].armed, "Disarmed: neither canopy armed");
            armed.backend.flight.arm = 1; d = ac.hud_data(4000000, false);
            check(d.panels[0].armed && d.panels[1].armed && d.panels[0].state == "ARMED" && !d.panels[0].fresh,
                  "Arm state gone stale: the last one kept, both canopies armed, dimmed");
            armed.backend.flight.arm = 0; d = ac.hud_data(4000000, false);
            check(!d.panels[0].armed && d.panels[0].state == "DISARMED" && !d.panels[0].fresh,
                  "Disarmed gone stale: DISARMED kept, dimmed");
            Model none; Controller nc(none); d = nc.hud_data(4000000, false);
            check(!d.panels[0].armed && d.panels[0].state.empty(), "Nothing heard yet: no arm state");
        }
        {
            // A state going stale, and the link back with the same one, runs
            // no arm wipe.
            Model m; Controller c(m); auto& fl = m.backend.flight;
            fl.stamp_us = 1000000; fl.arm = 0; c.tick(1000000);
            c.tick(4000000); auto d = c.hud_data(4000000, false);
            check(d.panels[0].state == "DISARMED" && d.panels[0].state_old.empty() && d.panels[0].arm_front <= -canopy::kBleed,
                  "Disarmed gone stale: no wipe, the rules at rest");
            fl.stamp_us = 6000000; c.tick(6000000); d = c.hud_data(6100000, false);
            check(d.panels[0].state_old.empty() && d.panels[0].arm_front <= -canopy::kBleed, "Back disarmed: no wipe");
        }
        {
            // The arm wipe (ui/canopy.hpp): the accent runs in along both rules
            // and ARMED takes DISARMED over letter by letter; back on disarm.
            Model m; Controller c(m);
            auto& fl = m.backend.flight;
            uint64_t t = 1000000;
            fl.stamp_us = t; fl.arm = 0; c.tick(t);
            auto d = c.hud_data(t, false);
            check(d.panels[0].state == "DISARMED" && d.panels[0].state_old.empty() && d.panels[0].arm_front <= -canopy::kBleed,
                  "The first reading settles: no wipe, the rules at rest");
            t += 100000; fl.stamp_us = t; c.tick(t); fl.arm = 1; t += 50000; fl.stamp_us = t; c.tick(t);
            d = c.hud_data(t + 450000, false);
            check(d.panels[0].state == "ARMED" && d.panels[0].state_old == "DISARMED", "Arming: ARMED over DISARMED");
            check(d.panels[0].arm_front > 0 && d.panels[0].arm_front < canopy::kFrameEnd &&
                  d.panels[1].arm_front == d.panels[0].arm_front, "Half way: the front mid-frame, the same on both blades");
            d = c.hud_data(t + 950000, false);
            check(d.panels[0].state_old.empty() && d.panels[0].arm_front >= canopy::kFrameEnd, "Done: the accent the whole way");
            fl.have_timer = true; fl.timer_s = 75;
            for (int i = 1; i <= 25; ++i) { t += 100000; fl.stamp_us = t; c.tick(t); }
            check(c.hud_data(t, false).panels[0].state == "1'15\"", "Then the flight timer");
            fl.arm = 0; t += 100000; fl.stamp_us = t; c.tick(t);
            d = c.hud_data(t + 450000, false);
            check(d.panels[0].state == "DISARMED" && d.panels[0].state_old == "1'15\"" && d.panels[0].arm_front < canopy::kFrameEnd,
                  "Disarming: DISARMED back over the timer, from the tip");
            const auto sw = canopy::state_wipe(true, 50, 40, 100, 120);
            check(sw.new_from == 0 && std::fabs(sw.new_to - 0.1f) < 1e-5f && std::fabs(sw.old_from - 10.0f / 120) < 1e-5f && sw.old_to == 1,
                  "Arming: the new word up to the front, the old one from it");
            const auto sd = canopy::state_wipe(false, 50, 40, 100, 120);
            check(std::fabs(sd.new_from - 0.1f) < 1e-5f && sd.new_to == 1 && sd.old_from == 0 && std::fabs(sd.old_to - 10.0f / 120) < 1e-5f,
                  "Disarming: the new word from the front, the old one up to it");
        }

        Model model;
        Controller controller(model);
        model.backend.vrx = t;
        controller.tick(1000100);
        check(model.status(1000100) == "LINK UP / NO VALID MCS", "No fabricated streaming state");
        model.backend.vrx.mcs = 4;
        controller.tick(1000200);
        check(model.visual.visible && model.visual.animating && model.visual.rule == 0, "Acquisition start");
        controller.tick(1420200);
        check(!model.visual.animating && model.visual.block == 1, "Acquisition settles");
        model.backend.vrx.connected = false;
        // The aircraft is let go as on the VRX Pro (canopy::AircraftPresence):
        // its evidence lasts 3 s from the last link (1.42 s), then 1.5 s of hold.
        controller.tick(1500000);
        controller.tick(4500000);   // evidence gone: the hold starts
        check(model.visual.idle_dim == 1 && model.visual.mark == 0, "A lost link held: the panels as they were");
        controller.tick(6000000);   // the hold over: IDLE_2 from here
        controller.tick(6240000);
        check(std::abs(model.visual.idle_dim - 0.5f) < 0.001, "Original idle dim timing");
        controller.tick(6800000);
        check(model.visual.mark == 1 && !model.visual.animating, "Original idle transition settles");
        controller.key(Key::Enter);
        check(model.menu_open && model.stage == MenuStage::Pick, "OK wakes the canopy picker");
        controller.key(Key::Right); check(model.side == 1, "Pick air unit");
        controller.key(Key::Left); controller.key(Key::Enter);
        check(model.stage == MenuStage::Browse && model.tab == 2, "Open the ground HUD blade");
        controller.key(Key::Right); // DISPLAY > Theme
        controller.key(Key::Enter); controller.key(Key::Down);
        check(model.stage == MenuStage::Edit && model.theme == 1, "Preview local theme in an edit transaction");
        controller.key(Key::Back);
        check(model.stage == MenuStage::Browse && model.theme == 1 && model.pending("theme"), "Back folds an edit and keeps the pending preview like VRX Pro");
        controller.key(Key::Enter); controller.key(Key::Enter);
        check(model.stage == MenuStage::Browse && model.theme == 1 && !model.pending("theme"), "OK commits the preview");
        for (int i = 0; i < 40; ++i) controller.key(Key::Down);
        check(model.selected < int(model.rows(1000000).size()), "Dynamic row bounds");
        controller.key(Key::Back); check(model.stage == MenuStage::Pick && model.menu_open, "Back folds the blade first");
        controller.key(Key::Back); check(!model.menu_open, "Back then closes the canopy");
        controller.key(Key::Enter); controller.key(Key::Enter);
        check(model.tab == 3, "Reopening remembers DISPLAY on the selected side");
        controller.key(Key::Enter); controller.key(Key::Down); check(model.theme == 2, "Theme preview");
        model.tab = 2; controller.key(Key::Enter);
        check(model.theme == 1 && model.stage == MenuStage::Browse, "Changing rows during editing cancels; it cannot activate another action");
        // (No Signal, the row before the heading: after UI Scaling, HUD Height and HUD Inset.)
        model.tab = 3; model.selected = 5; controller.key(Key::Down);
        check(model.selected == 7, "Navigation skips the ADVANCED group heading");
        model.selected = 1; controller.key(Key::Enter);
        check(model.stage == MenuStage::Browse, "Unavailable controls cannot start editing");
        model.tab = 2; model.selected = 0; controller.key(Key::Enter); controller.key(Key::Up); controller.key(Key::Enter);
        check(!model.show_hud && controller.hud_data(2300000).panels[0].visible, "HUD visibility setting applies");
        controller.key(Key::Menu);
        check(!controller.hud_data(2300000).panels[0].visible, "HUD OFF hides the canopy outside the menu");
        model.show_hud = true;
        // Applying one setting must not accidentally save a different row's
        // unfinished preview. Both may be visible while browsing the menu.
        Model pending_model; Controller pending_controller(pending_model);
        UiPreferences saved;
        pending_controller.save_preferences = [&](const UiPreferences& p) { saved = p; };
        pending_controller.key(Key::Enter); pending_controller.key(Key::Enter);
        pending_controller.key(Key::Enter); pending_controller.key(Key::Up); pending_controller.key(Key::Back);
        pending_controller.key(Key::Right); pending_controller.key(Key::Enter);
        pending_controller.key(Key::Down); pending_controller.key(Key::Enter);
        check(saved.hud && saved.theme == 1 && pending_model.pending("hud"), "Applying Theme does not save pending HUD OFF");
        pending_controller.key(Key::Left); pending_controller.key(Key::Enter); pending_controller.key(Key::Enter);
        check(!saved.hud && saved.theme == 1 && !pending_model.pending("hud"), "A pending row is applied independently");
        Model motion_model; Controller motion_controller(motion_model);
        motion_model.dynamic=2;
        UiPreferences motion_saved;int motion_saves=0;
        motion_controller.save_preferences=[&](const UiPreferences& p){motion_saved=p;++motion_saves;};
        motion_controller.key(Key::Enter);motion_controller.key(Key::Enter);
        const auto motion_rows=motion_model.rows(2300000);
        const auto dynamic_row=std::find_if(motion_rows.begin(),motion_rows.end(),[](const auto& row){return row.id=="dynamic";});
        check(dynamic_row!=motion_rows.end(),"Dynamic HUD setting is present");
        motion_model.selected=int(dynamic_row-motion_rows.begin());
        motion_controller.key(Key::Enter);motion_controller.key(Key::Up);motion_controller.key(Key::Up);
        check(motion_model.dynamic==0,"Dynamic HUD OFF previews through menu input");
        motion_controller.key(Key::Enter);motion_controller.key(Key::Back);motion_controller.key(Key::Back);
        check(motion_model.dynamic==0 && motion_saved.dynamic==0 && motion_saves==1,"Dynamic HUD OFF commits and stays disabled after closing menu");
        Model reloaded_motion;reloaded_motion.set_preferences(motion_saved);
        check(reloaded_motion.dynamic==0,"Reloading preferences preserves Dynamic HUD OFF");
        Model failure;
        Controller failure_controller(failure);
        failure_controller.save_preferences = [](const UiPreferences&) { throw std::runtime_error("read-only config"); };
        failure_controller.key(Key::Enter); failure_controller.key(Key::Enter); failure_controller.key(Key::Right); failure_controller.key(Key::Enter); failure_controller.key(Key::Down); failure_controller.key(Key::Enter);
        check(failure.theme == 0 && failure.feedback.find("Save failed") != std::string::npos, "Failed persistence rolls back the preview");
        Key parsed;
        check(parse_key(" OK\n", parsed) && parsed == Key::Enter && !parse_key("bind", parsed), "Named controls are restricted to UI keys");
        check(parse_key("rec",parsed) && parsed==Key::Record,"REC maps to the gallery record button");
        {
            Model gallery;Controller gc(gallery);gc.set_scene(SceneMode::GalleryBrowse);
            gallery.backend.recordings={{"one.mp4",1},{"two.mp4",2}};
            gc.gallery_listed();gc.key(Key::Left);   // the newest, left of the live tile
            std::string action;
            gc.apply_receiver=[&](const std::string& id,int){action=id;return std::string("Action requested");};
            gc.key(Key::Record);gc.key(Key::Record,true);
            check(gallery.gallery_delete_name=="one.mp4" && !gallery.gallery_delete_chosen,"REC asks to delete, CANCEL lit; held REC is ignored");
            gc.key(Key::Down);gc.key(Key::Up);
            check(gallery.gallery_selected==1 && gallery.gallery_delete_name=="one.mp4","The question's arrows do not move the gallery");
            gc.key(Key::Enter);
            check(action.empty() && gallery.gallery_delete_name.empty(),"OK on CANCEL closes the question");
            gc.key(Key::Record);gc.key(Key::Right);gc.key(Key::Back);
            check(action.empty() && gallery.gallery_delete_name.empty() && gallery.scene==SceneMode::GalleryBrowse,"Back cancels the question, still in the gallery");
            gc.key(Key::Down);gc.key(Key::Right);gc.key(Key::Left);gc.key(Key::Enter);
            check(action.empty(),"LEFT selects Cancel before confirming deletion");
            gc.key(Key::Record);
            std::reverse(gallery.backend.recordings.begin(),gallery.backend.recordings.end());
            gc.key(Key::Right);gc.key(Key::Enter);
            check(action=="delete:one.mp4" && gallery.gallery_delete_name.empty(),"Deletion stays pinned across a catalog refresh and closes the question");
            gallery.backend.recordings={{"one.mp4",1},{"two.mp4",2}};gc.gallery_listed();
            gc.apply_receiver=[](const std::string&,int)->std::string{throw std::runtime_error("Storage busy");};
            gc.key(Key::Record);gc.key(Key::Right);gc.key(Key::Enter);
            check(gallery.feedback=="Storage busy" && gallery.gallery_delete_name.empty(),"Deletion errors return to the gallery");
            gc.key(Key::Record);gc.key(Key::Record);
            check(gallery.gallery_delete_name.empty(),"REC closes the question");
            gallery.backend.recordings.clear();gc.gallery_listed();gc.key(Key::Record);
            check(gallery.gallery_delete_name.empty(),"An empty gallery has nothing to delete");
            gallery.backend.recordings={{"one.mp4",1}};gc.gallery_listed();gc.key(Key::Left);gc.key(Key::Record);
            gc.set_scene(SceneMode::GalleryPlayback);gc.key(Key::Record);
            check(gallery.gallery_delete_name.empty(),"Scene changes dismiss the question; REC does not delete during playback");
        }
        model.key_repeat = false; const auto keys_before = model.key_count;
        controller.key(Key::Up, true); check(model.key_count == keys_before, "Disabled repeats do not move the menu");
        model.key_repeat = true; controller.key(Key::Menu, true); check(model.key_count == keys_before, "Menu keys never auto-repeat");
        controller.set_scene(SceneMode::GalleryBrowse);
        check(!model.hud_visible() && !controller.hud_data(2300000).enabled, "Gallery browsing hides the passive HUD");
        controller.set_scene(SceneMode::GalleryPlayback);
        check(!model.hud_visible(), "Legacy playback hides live HUD readings");
        auto recorded=std::make_shared<HudData>();recorded->panels[0].content.figures[0].value="16.40";
        model.backend.playback_hud=recorded;model.playback_hud_enabled=true;
        check(model.hud_visible() && controller.hud_data(2300000).panels[0].content.figures[0].value=="16.40", "Playback uses recorded HUD values");
        controller.key(Key::Up);check(!model.hud_visible() && !controller.hud_data(2300000).enabled,"Playback HUD can be hidden");
        controller.key(Key::Up);check(model.hud_visible(),"Playback HUD can be restored");
        controller.key(Key::Down);
        check(!model.playback_controls_visible && model.hud_visible(),"Down hides playback controls independently of HUD");
        controller.key(Key::Down,true);
        check(!model.playback_controls_visible,"Holding Down does not repeatedly toggle playback controls");
        controller.key(Key::Down);check(model.playback_controls_visible,"Down restores playback controls");
        controller.key(Key::Down);controller.set_scene(SceneMode::GalleryPlayback);
        check(model.playback_controls_visible,"New playback restores visible controls");
        model.backend.playback_hud.reset();
        std::string playback_action;int playback_value=0;
        controller.apply_receiver=[&](const std::string& id,int value){playback_action=id;playback_value=value;return std::string();};
        controller.key(Key::Enter);
        check(playback_action=="playback_pause", "OK toggles playback pause");
        controller.key(Key::Left);check(playback_action=="playback_seek" && playback_value==-5,"Left seeks five seconds backward");
        controller.key(Key::Right);check(playback_action=="playback_seek" && playback_value==5,"Right seeks five seconds forward");
        controller.key(Key::Right,true);check(playback_action=="playback_seek" && playback_value==5,"Held arrows repeat seeking");
        controller.key(Key::Back);
        check(model.scene_mode()==SceneMode::GalleryBrowse && playback_action=="playback_stop", "Back stops playback and restores the catalog");
        controller.key(Key::Back);
        check(model.scene_mode() == SceneMode::Live && model.hud_visible(), "Back from gallery restores live HUD visibility");
        model.backend.controls["gallery"].enabled=true;
        controller.key(Key::Back);
        check(model.scene_mode()==SceneMode::GalleryBrowse,"Back on live picture opens gallery like VRX Pro");
        controller.key(Key::Back);
        model.backend.flight.stamp_us = 3000000;
        model.backend.flight.have_rssi = true; model.backend.flight.rssi_pct = 45;
        controller.tick(3000000);
        check(controller.hud_data(3000000).panels[1].content.tracks[0].label == "RC RSSI" &&
              controller.hud_data(3000000).panels[1].content.tracks[0].level == 0.45f, "Controller supplies interpreted RC data to the passive HUD");
        const auto instruments = controller.hud_data(3000000);
        check(instruments.metric(HudMetricId::Rc)->valid && instruments.metric(HudMetricId::Rc)->value == "45" &&
              !instruments.metric(HudMetricId::Altitude)->valid && instruments.metric(HudMetricId::Altitude)->value == "--",
              "Reference-inspired instruments use available readings and explicit missing values");
        check(!controller.hud_data(5000000).metric(HudMetricId::Rc)->valid, "Instrument validity expires with source telemetry");

        TerminalDecoder terminal;
        std::vector<Key> keys;
        const KeySink receive_key = [&](Key key, bool) { keys.push_back(key); };
        terminal.feed("\x1b", 1, 1000, receive_key);
        terminal.feed("[", 1, 2000, receive_key);
        terminal.feed("1;2A", 4, 3000, receive_key);
        check(keys == std::vector<Key>{Key::Up}, "Fragmented/modifier arrow escape sequence");
        terminal.feed("\r", 1, 4000, receive_key); terminal.feed("\n", 1, 5000, receive_key);
        check(keys.size() == 2 && keys.back() == Key::Enter, "CRLF is one OK, not edit plus apply");
        terminal.feed("\x1b", 1, 6000, receive_key); terminal.expire(160001, receive_key);
        check(keys.back() == Key::Back, "Standalone escape backs out after a bounded wait");
        Key from_evdev;
        check(evdev_key(103, from_evdev) && from_evdev == Key::Up && evdev_key(17, from_evdev) && from_evdev == Key::Up &&
              evdev_key(1, from_evdev) && from_evdev == Key::Back && !evdev_key(115, from_evdev),
              "Input devices' keys: the arrows and WASD, Esc back, the VRX Pro's BIND (volume up) none");
        bool repeated;
        const uint8_t stock_up[] = {0x40, 0, 0}, debug[] = {0x40, 9, 0}, long_ok[] = {0x40, 4, 1};
        check(stock_key(stock_up, 3, parsed, repeated) && parsed == Key::Up && !repeated, "Validated stock menu-key mapping");
        check(!stock_key(debug, 3, parsed, repeated) && !stock_key(long_ok, 3, parsed, repeated), "Unmapped/debug/long stock keys are not actions");

        const char* temporary_root = std::getenv("TMPDIR");
        const std::string settings_pattern = std::string(temporary_root ? temporary_root : "/tmp") + "/kestrel-ui-settings-test-XXXXXX";
        std::vector<char> settings_directory(settings_pattern.begin(), settings_pattern.end()); settings_directory.push_back('\0');
        if (!mkdtemp(settings_directory.data())) throw std::runtime_error("Cannot create preferences test directory");
        const std::string settings_path = std::string(settings_directory.data()) + "/ui.conf";
        { std::ofstream old(settings_path); old << "KESTREL_UI_SETTINGS=1\ntheme=2\nfps=30\n"; }
        const auto older = read_preferences_file(settings_path);
        check(older.battery==0 && older.battery_cells==0,"A file from before the battery settings loads as LiPo, AUTO");
        check(older.voltage_offset_mv==0,"A file from before voltage offset loads as 0 mV");
        { std::ofstream bad(settings_path); bad << "KESTREL_UI_SETTINGS=1\nbattery_cells=7\n"; }
        bool bad_cells = false;
        try { read_preferences_file(settings_path); } catch (const std::exception&) { bad_cells = true; }
        check(bad_cells,"Battery cells outside 0-6 are refused");
        for (const char* line : {"voltage_offset_mv=1550", "voltage_offset_mv=-1050", "voltage_offset_mv=25"}) {
            std::ofstream bad(settings_path); bad << "KESTREL_UI_SETTINGS=1\n" << line << "\n";
            bool rejected = false;
            try { read_preferences_file(settings_path); } catch (const std::exception&) { rejected = true; }
            check(rejected, (std::string("Invalid voltage offset rejected: ") + line).c_str());
        }
        { std::ofstream invalid(settings_path); invalid << "UNRELATED_USER_FILE=1\n"; }
        bool invalid_settings = false;
        try { read_preferences_file(settings_path); } catch (const std::runtime_error&) { invalid_settings = true; }
        check(invalid_settings, "Unrelated configuration is not adopted/overwritten");
        unlink(settings_path.c_str()); rmdir(settings_directory.data());
        for (float x : {0.0f, 156.0f, 300.0f}) {
            auto l = canopy::project(1920, 1080, true, x, 526);
            auto r = canopy::project(1920, 1080, false, x, 526);
            check(std::abs(l.x + r.x - 1920) < 0.01 && std::abs(l.y - r.y) < 0.01, "Canopy projection mirror symmetry");
        }
        for (auto size : {canopy::Point{1920, 1080}, canopy::Point{1280, 720}})
            for (bool left : {true, false}) for (float x : {-60.0f, 14.0f, 156.0f, 252.0f, 300.0f})
                for (float y : {456.0f, 512.0f, 526.0f, 596.0f}) {
                    const auto p = canopy::project(int(size.x), int(size.y), left, x, y);
                    const auto ref = gles_projection(int(size.x), int(size.y), left, x, y);
                    check(std::abs(p.x - ref.x) < 0.01f && std::abs(p.y - ref.y) < 0.01f, "Software asset geometry matches GLES matrix chain");
                }
        canopy::AlphaSurface pattern{0, 0, 3, 2, {10, 20, 30, 40, 50, 60}};
        auto identity = canopy::warp_alpha(pattern, {{{2, 3}, {5, 3}, {5, 5}, {2, 5}}}, 10, 10);
        check(identity.x == 2 && identity.y == 3 && identity.width == 3 && identity.height == 2 && identity.pixels == pattern.pixels,
              "Identity warp preserves asymmetric texels without a triangle seam");
        auto clipped = canopy::warp_alpha(pattern, {{{-1, 0}, {2, 0}, {2, 2}, {-1, 2}}}, 10, 10);
        check(clipped.width == 2 && clipped.pixels == std::vector<uint8_t>({20, 30, 50, 60}), "Warp clipping preserves source offsets");
        {
            // Flat text scaled (PerspectiveText::canvas past the atlases): the separable path
            // gives every pixel the general loop gives, scaled up, down, clipped and off the grid.
            canopy::AlphaSurface text{0, 0, 96, 64, std::vector<uint8_t>(96 * 64)};
            uint32_t seed = 7;
            for (auto& p : text.pixels) { seed = seed * 1664525u + 1013904223u; p = uint8_t(seed >> 24); }
            bool same = true;
            for (auto quad : std::vector<std::array<canopy::Point, 4>>{
                     {{{0, 0}, {201.6f, 0}, {201.6f, 134.4f}, {0, 134.4f}}},
                     {{{0, 0}, {249.6f, 0}, {249.6f, 166.4f}, {0, 166.4f}}},
                     {{{0, 0}, {50.5f, 0}, {50.5f, 33.7f}, {0, 33.7f}}},
                     {{{3.25f, 7.5f}, {1003.25f, 7.5f}, {1003.25f, 90.5f}, {3.25f, 90.5f}}},
                     {{{-40, -10}, {300, -10}, {300, 120}, {-40, 120}}}}) {
                const auto fast = canopy::warp_alpha(text, quad, 1920, 1080), slow = canopy::warp_alpha(text, quad, 1920, 1080, false);
                same = same && fast.x == slow.x && fast.y == slow.y && fast.width == slow.width && fast.height == slow.height &&
                       fast.pixels == slow.pixels;
            }
            check(same, "A flat warp's separable sampling gives the general loop's pixels");
        }
        for (bool left : {true, false}) {
            const auto quad = canopy::text_quad(1920, 1080, left, 14, 512, canopy::kTextBig, 96, 80, !left);
            check(quad[1].x > quad[0].x && quad[2].x > quad[3].x, "Right panel text is never mirrored");
            canopy::Homography map(quad);
            for (auto uv : {canopy::Point{0.2f, 0.3f}, canopy::Point{0.5f, 0.5f}, canopy::Point{0.8f, 0.7f}}) {
                const auto p = map.forward(uv.x, uv.y), back = map.inverse(p.x, p.y);
                check(std::abs(back.x - uv.x) < 0.0001 && std::abs(back.y - uv.y) < 0.0001, "Projective mapping round trip");
                const auto f = canopy::screen_frame(1920, 1080);
                float wx = left ? f.LXo(14) : f.RXo(14) - 80 * canopy::kTextBig / 64;
                const auto ref = canopy::project_world(1920, 1080, left, wx + uv.x * 96 * canopy::kTextBig / 64,
                                                      f.MY(512) + (1 - uv.y) * canopy::kTextBig);
                check(std::abs(ref.x - p.x) < 0.01 && std::abs(ref.y - p.y) < 0.01, "Glyph interior follows true 3D perspective, not affine interpolation");
            }
        }
        bool rejected = false;
        try { canopy::Homography invalid({{{0, 0}, {1, 1}, {0, 1}, {1, 0}}}); }
        catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "Reject folded quads");

        std::string atlas;
        auto put = [&](uint32_t v) { for (int i = 0; i < 4; ++i) atlas += char(v >> (8 * i)); };
        for (uint32_t v : {0x4649554bu, 1u, 40u, 64u, 48u, 2u}) put(v);
        for (uint32_t c : {63u, 65u}) {
            put(c); put(8); put(256);
            std::string pixels(8 * 64, '\0');
            pixels[44 * 8 + 2] = char(255);
            atlas += pixels;
        }
        for (int i = 0; i < 4; ++i) {
            const uint16_t kern = i == 3 ? 0xffc0 : 0; // AA -1 pixel, others zero.
            atlas += char(kern); atlas += char(kern >> 8);
        }
        std::istringstream input(atlas);
        FontAtlas font(input);
        check(font.advance("AA") == 7 && font.advance("A?") == 8, "Baked kerning and fractional advance units");
        auto glyphs = font.rasterize("AA");
        check(glyphs.height == 64 && glyphs.pixels[44 * glyphs.width + 2] == 255 &&
              glyphs.pixels[44 * glyphs.width + 5] == 255, "Glyph rasterization uses the baked baseline and kerning");
        check(font.advance("\xe2\x80\xa2") == 4, "Unavailable Unicode falls back as one glyph, not three bytes");
        rejected = false;
        try { std::istringstream short_input(atlas.substr(0, atlas.size() - 1)); FontAtlas invalid(short_input); }
        catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "Reject truncated kerning data");
        if (argc == 3 && std::string(argv[1]) == "--font") {
            FontAtlas real_font(argv[2]);
            // Spaced as the VRX Pro's cairo sets it: whole-pixel advances, no kerning.
            check(real_font.advance("AV") == real_font.advance("A") + real_font.advance("V") &&
                  real_font.advance("DISPLAY") == 161, "Real Chakra Petch spaced as the VRX Pro");
            check(real_font.rasterize("VRX 58C \xe2\x80\xa2 11.5V").pixels.size() < 128 * 1024, "Real HUD text stays bounded");
        }
        {
            Model native; Controller c(native);
            auto& t = native.backend.vrx;
            const uint64_t now = 10000000;
            t.stamp_us = now; t.connected = true; t.mcs = 5; t.frequency_mhz = 5800;
            native.backend.media.video_monitored = true;
            check(native.show_status(now) && native.status(now) == "RF CONNECTED / WAITING FOR VIDEO",
                  "RF association must not imply decoded video");
            auto data = c.hud_data(now);
            for (const auto& metric : data.metrics) {
                if (metric.id == HudMetricId::CpuTemperature || metric.id == HudMetricId::RfTemperatureRaw ||
                    metric.id == HudMetricId::ReceiverVoltage || metric.id == HudMetricId::QualityRaw)
                    check(!metric.valid, "Missing native sensors must remain unavailable");
            }
            native.backend.media.video_stamp_us = now;
            check(!native.show_status(now), "A decoded frame clears waiting-for-video");
            t.stamp_us = 0; t.connected = false;
            check(!native.show_status(now) && native.status(now) == "RECEIVING VIDEO",
                  "Fresh decoded video must not be hidden by missing RF telemetry");
            check(!native.backend.vrx.link_valid(now), "Video must not invent an RF connection");
            t.stamp_us = now + 2000000; t.connected = true;
            check(native.show_status(now + 2000000), "Video silence reopens status even with fresh RF stats");
        }
        {
            auto prefs=model.preferences(); prefs.link_edge_warning=false;
            model.set_preferences(prefs);
            check(!model.preferences().link_edge_warning,"Edge warning preference round trip");
        }
        {
            LinkWarning warning;
            warning.update(1000000,true,0,true,0,false);
            check(warning.level()==0,"No stall before first frame on connection");
            warning.update(1100000,true,1,true,1100000,false);
            check(warning.level()==1,"Amber range");
            warning.update(1200000,true,2,true,1200000,false);
            check(warning.level()==2,"Red range immediately");
            warning.update(1300000,true,0,true,1300000,false);
            warning.update(3299999,true,0,true,3299999,false);
            check(warning.level()==2,"Recovery holds two seconds");
            warning.update(3300000,true,0,true,3300000,false);
            check(warning.level()==0,"Stable recovery clears warning");
            warning.update(3700000,true,0,true,3300000,false);
            check(warning.level()==0,"400ms boundary still healthy");
            warning.update(3700001,true,0,true,3300000,false);
            check(warning.level()==2,"Video stall overrides a good range");
            warning.update(3800000,false,0,true,3300000,false);
            warning.update(5900000,false,0,true,3300000,false);
            check(warning.level()==0,"Disconnect clears held warning");
            warning.update(6000000,true,0,true,3300000,false);
            check(warning.level()==0,"Old connection frame cannot trigger a new stall");
            warning.update(6100000,true,0,true,6000000,true);
            warning.update(7200000,true,0,true,6000000,true);
            check(warning.level()==0,"Paused gallery is not a live video stall");
        }
        {
            // A new link: nothing until 3 s after its first picture.
            LinkWarning warning(2000000,3000000);
            warning.update(1000000,true,2,true,0,false);
            check(warning.level()==0,"No warning before the first picture");
            warning.update(2000000,true,2,true,2000000,false);
            warning.update(2500000,true,2,true,2000000,false);
            check(warning.level()==0,"Neither range nor a stall in the 3 s after it");
            warning.update(4999999,true,2,true,4999999,false);
            check(warning.level()==0,"Still settling");
            warning.update(5000000,true,1,true,5000000,false);
            check(warning.level()==0,"Settled, but the MCS is still climbing");
            warning.update(5600000,true,1,true,5000000,false);
            check(warning.level()==2,"Settled: a frozen picture counts");
            warning.update(5700000,true,0,true,5700000,false);
            warning.update(8000000,true,1,true,8000000,false);
            check(warning.level()==1,"The MCS was fine once: the range counts");
            warning.update(8100000,false,0,true,8000000,false);
            warning.update(9000000,true,2,true,8000000,false);
            warning.update(18999999,true,2,true,8000000,false);
            check(warning.level()==0,"Settling again on the next link, no picture yet");
            warning.update(23999999,true,2,true,8000000,false);
            check(warning.level()==0,"No picture: the range waits 15 s");
            warning.update(24000000,true,2,true,8000000,false);
            check(warning.level()==2,"No picture at all: the range counts 15 s in");
        }
        {
            // The VRX Pro's: no hold.
            LinkWarning warning(0);
            warning.update(1000000,true,2,true,1000000,false);
            warning.update(1000001,true,0,true,1000001,false);
            check(warning.level()==0,"No hold: better at once");
            warning.update(1500000,true,0,true,1000001,false);
            check(warning.level()==2,"No hold: a stall is still red");
            warning.update(1500001,false,0,true,1000001,false);
            check(warning.level()==0,"No hold: gone with the link");
        }
        {
            // The VRX Pro's range blocks (system/gnd/link_range.hpp), by the
            // radio's MCS index (MCS + 2) and bandwidth step (4 = 20 MHz).
            const auto full=gnd::link_range(true,8,4,501,26);
            check(full.blocks==8 && full.warning()==0,"20 MHz MCS 6 at full AUTO power is 8 blocks, fine");
            check(gnd::link_range(true,7,4,501,26).warning()==1,"20 MHz MCS 5 is amber");
            check(gnd::link_range(true,5,3,501,26).warning()==2,"10 MHz MCS 3 is red");
            check(gnd::link_range(true,8,4,500,0).blocks==9,"A fixed power has no power lever");
            check(gnd::link_range(true,0,4,501,26).blocks<0 && gnd::link_range(false,8,4,501,26).blocks<0,
                  "No MCS reading or no link: no verdict");
            Model m; const uint64_t now=10000000;
            m.backend.vrx.connected=true; m.backend.vrx.stamp_us=now; m.backend.vrx.mcs=8;
            m.backend.link.bandwidth_step=4; m.backend.link.air_power_mw=501; m.backend.link.air_live_dbm=26;
            check(m.link_range(now).blocks==8,"Model reads the range from the backend");
            check(m.focus_row("screen_mode",now) && m.side==0 && m.rows(now)[m.selected].id=="screen_mode",
                  "Focus finds the Screen Mode row wherever it is");
            check(!m.focus_row("no such row",now),"Focus on a missing row fails");
        }
        {
            Model m; Controller c(m); auto& b=m.backend;
            uint64_t now=10000000;
            // MCS index 5 (MCS 3) at 20 MHz on 100 mW AUTO: 6 of 12 range blocks, amber.
            b.vrx.connected=true; b.vrx.mcs=5; b.vrx.stamp_us=now; b.vrx.frequency_mhz=5839;
            b.link={1234,4,101,4.4f,9.7f,true,true,88};
            b.video={now,1920,1080,59,42};
            b.media.video_stamp_us=now;   // a picture up (the rates need one, as on the VRX Pro)
            m.assume_live_video(now);
            b.media.recording=true; b.media.recording_id="first";
            b.flight.stamp_us=now; b.flight.arm=1; b.flight.have_timer=true; b.flight.timer_s=25;
            c.tick(now); c.tick(now+500000);
            auto h=c.hud_data(now+500000);
            check(c.recording_time(now)=="0:00" && h.panels[0].state=="ARMED","Recording starts immediately, arm transition held");
            check(c.hud_data(now).panels[0].recording && c.hud_data(now).panels[0].rec_dot &&
                  !c.hud_data(now+600000).panels[0].rec_dot && c.hud_data(now+1100000).panels[0].rec_dot,
                  "REC's dot lit half of each second from the recording's start");
            check(!c.hud_data(now).panels[0].rec_direct, "REC's dot is whole for a recording encoded here");
            b.media.recording_direct=true;
            check(c.hud_data(now).panels[0].rec_direct && !c.hud_data(now).panels[1].rec_direct, "and hollow for the stream as it comes, on the left blade");
            b.media.recording=false;
            check(!c.hud_data(now).panels[0].rec_direct, "not without a recording");
            b.media.recording=true; b.media.recording_direct=false;
            m.debug = true; b.wifi_ap = true;
            check(c.hud_data(now).panels[0].wifi && !c.hud_data(now).panels[0].debug, "WiFi's icon; no Debug icon where Debug is not offered");
            m.menu.hud.card_logs = true;
            check(c.hud_data(now).panels[0].debug && !c.hud_data(now).panels[1].debug, "Debug's icon on the left blade only");
            m.debug = false; b.wifi_ap = false; m.menu.hud.card_logs = false;
            check(h.panels[0].content.tracks[0].label=="CELL","Cell gauge independent of primary voltage preference");
            check(h.panels[1].content.figures[1].value=="1234" && canopy::row_text(h.panels[0].content.rows[0]).find("1.23km")!=std::string::npos,"Calibrated distance in both wings");
            check(h.panels[1].state=="STANDBY" && canopy::row_text(h.panels[1].content.rows[0]).find("5839@20MHz")!=std::string::npos &&
                  canopy::row_text(h.panels[1].content.rows[0]).find("25mW (A)")!=std::string::npos,"Native link details populated (in standby: its 13 dBm, AUTO)");
            // The link's amber waits for it to settle (ui/link_warning.hpp):
            // with no picture monitored, 15 s after link-up for the range.
            check(h.panels[1].content.tracks[1].link_alert==0,"No link alert while a new link settles");
            uint64_t later=now;
            for(int i=0;i<32;++i){ later+=500000; b.vrx.stamp_us=later; c.tick(later); }
            const auto settled=c.hud_data(later);
            check(settled.panels[1].content.rows[0].parts.back().alert==2 && settled.panels[1].content.tracks[1].link_alert==1,"Temperature and link alerts independent");
            check(canopy::row_text(h.panels[1].content.rows[1]).find("4.4/9.7Mbps")!=std::string::npos && canopy::row_text(h.panels[1].content.rows[1]).find("42ms • 1080p60")!=std::string::npos,"Measured stream statistics and snapped camera mode");
            b.video.nslices=2; b.video.slice_ms={45,39,0,0};
            check(canopy::row_text(c.hud_data(now).panels[1].content.rows[1]).find("45|39ms • 1080p60")!=std::string::npos,"Each slice's latency, top first, as the VRX Pro");
            b.video.nslices=1;   // the video row is held 250 ms (canopy::FigureHold)
            check(canopy::row_text(c.hud_data(now+300000).panels[1].content.rows[1]).find("42ms • 1080p60")!=std::string::npos,"One slice: the picture's latency");
            b.video.nslices=0;
            m.show_hud=false;
            c.tick(now+65000000);
            check(!c.hud_data(now+65000000).enabled && c.recording_text(now+65000000)=="REC 1:05","Recording timer survives hidden HUD and stale RF");
            b.media.recording=false; c.tick(now+66000000);
            check(c.recording_text(now+66000000).empty(),"Recording stop clears indicator");
            b.media.recording=true; b.media.recording_id="second"; c.tick(now+67000000);
            check(c.recording_text(now+67000000)=="REC 0:00","New recording resets timer");
            m.show_hud=true;
            h=c.hud_data(now+67000000);
            check(!h.panels[1].content.figures[1].known && canopy::row_text(h.panels[1].content.rows[0]).find("mW")==std::string::npos && canopy::row_text(h.panels[1].content.rows[1]).find("ms")==std::string::npos,"Expired readings are not displayed as current");
            check(canopy::row_text(h.panels[1].content.rows[1]).find("1080p")!=std::string::npos && canopy::row_text(h.panels[1].content.rows[1]).find("1080p60")==std::string::npos,
                  "Pictures stopped: the size as last decoded, no rate (as the VRX Pro)");
        }
        {
            // DISPLAY > UI Scaling: the canopy wings grow and shrink as a whole,
            // as on the VRX Pro (canopy_frame's s), anchored at the screen's
            // edges and bottom. The renderer's regions hold all of each panel,
            // stay in their half of the screen, and never collapse.
            for (auto [w, h] : {std::pair{1920, 1080}, std::pair{1280, 720}}) {
                int previous_height[2] = {0, 0}, previous_width[2] = {0, 0}, height_at_1x[2] = {0, 0};
                for (int tenths = 5; tenths <= 20; ++tenths) {
                    const float s = tenths / 10.0f;
                    hud_ipc::Region r[2];
                    for (int side = 0; side < 2; ++side) {
                        const bool left = side == 0;
                        r[side] = canopy_wing_region(w, h, left, s);
                        const auto& g = r[side];
                        check(g.x + g.width <= uint32_t(w) && g.y + g.height == uint32_t(h), "Wing region stays on screen, down to its bottom");
                        check(left ? g.x == 0 && g.x + g.width <= uint32_t(w / 2) : g.x >= uint32_t(w / 2) && g.x + g.width == uint32_t(w),
                              "Wing region stays in its half, anchored at its edge");
                        check(g.width >= uint32_t(w / 8) && g.height >= uint32_t(h / 8), "Wing region does not collapse at 0.5x");
                        check(int(g.height) >= previous_height[side] && int(g.width) >= previous_width[side], "Wing region grows with the scale");
                        previous_height[side] = int(g.height); previous_width[side] = int(g.width);
                        if (tenths == 10) height_at_1x[side] = int(g.height);
                        auto inside = [&](float x, float y) {
                            const auto p = canopy::project(w, h, left, x, y, s);
                            const float px = std::clamp(p.x, 0.0f, float(w - 1));
                            return px >= g.x && px < g.x + g.width && p.y >= g.y && p.y < h + 1;
                        };
                        // The rules' ends, the tracks' ends, the REC label's top, the wedge's tip.
                        for (auto [x, y] : {std::pair{252.0f, 456.0f}, {252.0f, 596.0f}, {271.0f, 516.0f}, {271.0f, 534.0f},
                                            {14.0f, 427.0f}, {200.0f, 427.0f}, {300.0f, 526.0f}, {-canopy::kBleed, 590.0f}})
                            check(inside(x, y), "Wing region holds the whole panel at every scale");
                        if (tenths % 5) continue;  // baking every scale is slow; 0.5x, 1.0x, 1.5x, 2.0x
                        const auto wedge = bake_wedge(w, h, left, s);
                        check(wedge.width > 0 && wedge.height > 0 && wedge.alpha.size() == size_t(wedge.width) * wedge.height,
                              "Wing ground bakes at every scale");
                        check(wedge.x >= int(g.x) && wedge.x + wedge.width <= int(g.x + g.width) && wedge.y >= int(g.y) &&
                              wedge.y + wedge.height <= h, "Wing ground lies inside its region");
                    }
                    check(r[0].x + r[0].width <= r[1].x, "Wing regions never overlap");
                }
                for (int side = 0; side < 2; ++side) {
                    const float grown = float(previous_height[side]) / height_at_1x[side];
                    check(grown > 1.7f && grown < 2.3f, "At 2.0x the wing is about twice as tall as at 1.0x");
                }
                // The rules are straight: every column's centre on the line
                // between the projected ends (they used to be 32 pieces, each
                // rounded to whole pixels), in tiles that join.
                for (float s : {0.5f, 1.0f, 2.0f}) for (bool left : {true, false}) for (float y : {456.0f, 596.0f}) {
                    const auto a = canopy::project(w, h, left, 0, y, s), b = canopy::project(w, h, left, 100, y, s);
                    const auto tiles = bake_rule(w, h, left, y, s);
                    check(!tiles.empty(), "A rule is baked");
                    for (size_t i = 0; i < tiles.size(); ++i) {
                        const auto& t = tiles[i];
                        if (i) check(t.x == tiles[i - 1].x + tiles[i - 1].width, "A rule's tiles join");
                        if (t.y + t.height >= h) continue;   // cut by the screen's bottom
                        for (int x = 0; x < t.width; ++x) {
                            float sum = 0, moment = 0;
                            for (int r = 0; r < t.height; ++r) {
                                const float v = t.alpha[size_t(r) * t.width + x];
                                sum += v; moment += v * (t.y + r + 0.5f);
                            }
                            if (sum < 100) continue;   // faded out, at the tip
                            const float line = a.y + (b.y - a.y) * (t.x + x + 0.5f - a.x) / (b.x - a.x);
                            check(std::abs(moment / sum - line) < 0.15f, "A rule is straight");
                        }
                    }
                }
                const auto small = bake_wedge(w, h, true, 0.5f), normal = bake_wedge(w, h, true, 1), large = bake_wedge(w, h, true, 2);
                check(small.height * 3 < normal.height * 2 && large.height * 2 > normal.height * 3 &&
                      small.width < normal.width && large.width > normal.width, "The wing's ground scales in both axes");
                const auto f1 = canopy::screen_frame(w, h, 1), f2 = canopy::screen_frame(w, h, 2);
                check(std::abs(f2.U - 2 * f1.U) < 1e-6f && std::abs(f2.UX - 2 * f1.UX) < 1e-6f && f2.BY == f1.BY && f2.LX == f1.LX,
                      "The scaled frame doubles rows and columns about the same edges and bottom");
            }
        }
        std::puts("PASS: telemetry freshness, shared canopy/GLES geometry, projective rasterization, baked fonts and menus");
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
