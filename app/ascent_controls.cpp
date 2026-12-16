#include "app/ascent_controls.hpp"
#include "ui/receiver_rows.hpp"
#include "ui/menu_rows.hpp"

namespace ascent {

void Controls::menu_caps(kestrel_ui::Model& model, bool beeper) {
    model.menu.beeper = beeper;   // ALERTS' sounds
    model.menu.display.calibrate_screen = true;
    model.menu.display.refresh_sync = true;
    // SYSTEM > Debug: the logs kept on the card (base/sd_log.hpp) and the
    // air unit's flight logs, as on the VRX Pro.
    model.menu.hud.card_logs = true;
    model.menu.display.no_signal = true;
    // DVR > Audio Record: the AR9311 recorder takes the air unit's
    // microphone (dvr/stream_recorder.cpp); the VRX Pro's does not.
    model.menu.dvr.audio_record = true;
}

void Controls::update(kestrel_ui::Model& model, const ControlFacts& f, uint64_t now) {
    auto& b = model.backend;
    receiver.update(b, now);
    {
        auto& c = b.controls["screen_mode"];
        c = {}; c.known = true; c.enabled = true;
        c.value = f.screen_mode_id;
        if (f.mode_pending) {
            c.action = true;
            c.text = "KEEP " + model.screen_mode;
            c.reason = "Press OK to keep. Reverting in " +
                       std::to_string((f.mode_deadline_us > now ? f.mode_deadline_us - now : 0) / 1000000 +
                                      (f.mode_deadline_us > now ? 1 : 0)) + " seconds.";
        } else {
            c.text = model.screen_mode;
            c.choices = f.screen_choices;
            if (c.choices.size() < 2) c.reason = "Additional modes require compatible firmware, monitor and compiled assets.";
        }
    }
    {
        auto& c = b.controls["calibrate_screen"];
        c = {}; c.known = true; c.action = true;
        c.enabled = !f.mode_pending && !f.calibrating;
        c.text = f.calibrated ? "DONE" : "NOT DONE";
        c.hint = "ENTER: START";
        if (!f.screen_has_id) c.warning = kestrel_ui::kNoScreenIdWarning;   // as the VRX Pro shows it
    }
    {
        const screen::SyncRow row = screen::sync_row(f.sync);
        auto& c = b.controls["refresh_sync"];
        c = {}; c.known = true; c.enabled = !f.calibrating;
        c.value = row.value;
        c.text = screen::refresh_sync_label(row.value);
        c.choices = row.choices;
        c.choice_help = row.helps;
    }
    {
        auto& c = b.controls["picture_size"];
        c = {}; c.known = true; c.enabled = true;
        c.value = f.picture_scale;
        c.text = std::to_string(f.picture_scale) + "%";
        for (int p = 100; p >= 60; p -= 5) c.choices.push_back({p, std::to_string(p) + "%"});
        if (f.picture_scale < 100 && f.picture_full_size)
            c.reason = "This video plays full size: at " + std::to_string(f.picture_scale) +
                       "% it cannot sit exactly under the HUD on this screen, or the decoder has no scaler.";
    }
    kestrel_ui::no_signal_control(b, f.no_signal);
    region.update(b);
    kestrel_ui::trick_controls(b, f.trick_mode, f.trick_best);
    channel.update(b, now, model.channel_open);
    {
        auto& c = b.controls["gallery"];
        c = {}; c.known = true; c.enabled = true; c.action = true;
        c.text = std::to_string(f.recordings) + " RECORDINGS";
    }
    {
        auto& c = b.controls["record"];
        c = {}; c.known = true; c.action = true;
        c.enabled = f.recording || (!f.playback_busy && f.storage_ready && f.video_fresh);
        c.text = f.recording ? "STOP" : f.finishing ? "SAVING" : "START";
        c.reason = f.recording_error.empty() ? "Records the received video without re-encoding." : f.recording_error;
    }
    kestrel_ui::dvr_source_control(b, false, false);
    kestrel_ui::dvr_storage_controls(b, f.recordings_dir, f.free_bytes,
                                     f.storage_ready ? "" : "Storage unavailable or less than 64 MiB free.");
}

std::string Controls::apply(const std::string& id, int value, kestrel_ui::Model& model, uint64_t now) {
    if (region.owns(id)) return region.apply(id, value);
    if (id == "channel" || id == "channel_hop") return channel.apply(id, value, model.backend);
    return receiver.apply(id, value, now);
}

}  // namespace ascent
