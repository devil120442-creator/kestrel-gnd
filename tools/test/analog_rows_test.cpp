// Unit test of hud/analog_rows.cpp, the analog receiver's rows on the shared
// menu: each a control read from the receiver's state, with its choices; a
// change told to the receiver once, with the value it lands on; Receiver and
// the rows of the OSD's own never told here (OK switches: OSD::analog_switch).
//   cmake -DKESTREL_TESTS=ON ... && ctest
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hud/analog_rows.hpp"
#include "ui/menu_rows.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// The receiver, as a list of what it was told.
struct FakeAnalog : gnd::Analog {
    std::vector<std::string> told;
    gnd::AnalogState state() const override { return {}; }
    uint32_t version() const override { return 0; }
    void watch(bus::Waker*) override {}
    void set_analog(bool on) override { told.push_back(std::string("analog ") + (on ? "1" : "0")); }
    void tune(int mhz) override { told.push_back("tune " + std::to_string(mhz)); }
    void set_antenna(int m) override { told.push_back("antenna " + std::to_string(m)); }
    void set_standard(int m) override { told.push_back("standard " + std::to_string(m)); }
    void set_sharpness(int l) override { told.push_back("sharpness " + std::to_string(l)); }
    void set_noise_reduction(bool on) override { told.push_back(std::string("nr ") + (on ? "1" : "0")); }
    void set_colour(bool on) override { told.push_back(std::string("colour ") + (on ? "1" : "0")); }
    void set_no_signal(int m) override { told.push_back("nosig " + std::to_string(m)); }
    void search() override { told.push_back("search"); }
    void search_cancel() override { told.push_back("cancel"); }
    void set_option(int id, int v) override { told.push_back("opt " + std::to_string(id) + " " + std::to_string(v)); }
};

static std::string labels(const kestrel_ui::ReceiverControl& c) {
    std::string s;
    for (const auto& x : c.choices) s += (s.empty() ? "" : ",") + x.label;
    return s;
}

int main() {
    using kestrel_ui::BackendState;
    // HD: only Receiver, reading HD; nothing of the analog receiver's settings.
    {
        BackendState b;
        gnd::AnalogState s;
        s.installed = true;
        hud::analog_controls(b, s);
        CHECK(b.controls.count("analog_rx") == 1);
        CHECK(b.controls["analog_rx"].text == "HD");
        CHECK(!b.controls["analog_rx"].live);   // switched on OK
        CHECK(b.controls.count("analog_freq") == 0);
        CHECK(b.controls.count("analog_brightness") == 0);
    }
    // ANALOG: every row of analog_rows has its control, the options' choices
    // in their steps, read as the menu shows them.
    {
        BackendState b;
        gnd::AnalogState s;
        s.installed = true;
        s.mode = gnd::ANALOG_ON;
        s.freq_mhz = 5740;
        s.locked = true;
        s.cn_db = 18.4f;
        s.gain_now = 37;
        s.ant_a_pct = 70;
        s.opt[gnd::kOptContrast] = 120;
        hud::analog_controls(b, s);
        CHECK(b.controls["analog_rx"].text == "ANALOG");
        kestrel_ui::AnalogCaps caps;
        caps.on = true;
        caps.hold_antenna = true;
        caps.diversity = true;
        for (int tab : {0, 1, 6})
            for (const auto& row : kestrel_ui::analog_rows(tab, caps))
                if (row.id != "analog_reset" && row.id != "analog_preset_save" && row.id != "analog_preset_load")   // (the OSD's)
                    CHECK(b.controls.count(row.id) == 1);
        CHECK(b.controls["analog_channel"].action);
        CHECK(b.controls["analog_channel"].text == "F1  5740 MHz");
        CHECK(b.controls["analog_freq"].text == "5740 MHz");
        CHECK(b.controls["analog_freq"].choices.size() == size_t(hud::kAnalogFreqMax - hud::kAnalogFreqMin + 1));
        CHECK(labels(b.controls["analog_fine_tune"]) == "AUTO,-3 MHz,-2 MHz,-1 MHz,+0 MHz,+1 MHz,+2 MHz,+3 MHz");
        CHECK(labels(b.controls["analog_gain"]) == "AUTO,1,2,3,4,5,6,7,8,9,10");
        CHECK(b.controls["analog_contrast"].text == "120 %");
        CHECK(b.controls["analog_contrast"].choices.size() == 11);   // 50 .. 150 in 10s
        CHECK(labels(b.controls["analog_aspect"]) == "4:3,16:9,ZOOM");
        // the reception's rows and the newer picture rows, at their defaults
        CHECK(labels(b.controls["analog_diversity"]) == "FRAME,LAST LINE,PER LINE");
        CHECK(b.controls["analog_diversity"].text == "PER LINE");
        CHECK(labels(b.controls["analog_narrow"]) == "OFF,AUTO,ALWAYS" && b.controls["analog_narrow"].text == "AUTO");
        CHECK(labels(b.controls["analog_weak_assist"]) == "OFF,AUTO" && b.controls["analog_weak_assist"].text == "AUTO");
        CHECK(labels(b.controls["analog_fade_hold"]) == "OFF,250 ms,500 ms,750 ms,1000 ms");
        CHECK(b.controls["analog_fade_hold"].text == "1000 ms");
        CHECK(b.controls["analog_white_level"].text == "100 IRE");
        CHECK(b.controls["analog_white_level"].choices.size() == 21);   // 50 .. 150 in 5s
        CHECK(b.controls["analog_colour_temp"].text == "+0" && b.controls["analog_colour_temp"].choices.size() == 21);
        CHECK(labels(b.controls["analog_preset"]) == "1,2,3");
        CHECK(labels(b.controls["analog_level_fix"]) == "OFF,ON" && b.controls["analog_level_fix"].text == "ON");
        CHECK(labels(b.controls["analog_display"]) == "WHOLE FIELDS,LOW DELAY");
        CHECK(b.controls["analog_display"].text == "LOW DELAY");
        CHECK(labels(b.controls["analog_antennas"]) == "SELECT,FUSION" && b.controls["analog_antennas"].text == "SELECT");
        CHECK(b.controls["analog_sharp"].text == "SHARP");
        CHECK(b.controls["analog_signal"].text == "18 dB  GAIN 37");
        CHECK(b.controls["analog_ant_use"].text == "A 70 %  B 30 %");
        CHECK(b.controls["analog_brightness"].live && b.controls["analog_ant"].live);
    }
    // A change: told once, with the value; not Receiver, not another row's.
    {
        FakeAnalog a;
        CHECK(hud::analog_apply("analog_freq", 5917, a));
        CHECK(hud::analog_apply("analog_ant", 2, a));
        CHECK(hud::analog_apply("analog_colour", 0, a));
        CHECK(hud::analog_apply("analog_gain", 4, a));
        CHECK(hud::analog_apply("analog_brightness", 99, a));   // clamped to its range
        CHECK(!hud::analog_apply("analog_rx", 1, a));
        CHECK(!hud::analog_apply("analog_channel", 0, a));
        CHECK(!hud::analog_apply("power", 2, a));
        const std::vector<std::string> want = {"tune 5917", "antenna 2", "colour 0",
                                               "opt " + std::to_string(gnd::kOptGain) + " 4",
                                               "opt " + std::to_string(gnd::kOptBrightness) + " 30"};
        CHECK(a.told == want);
    }
    // The shared lists: RADIO's tab in ANALOG, Antenna only where it can be
    // held; VIDEO's Hue not on a PAL picture.
    {
        kestrel_ui::AnalogCaps caps;
        caps.on = true;
        auto names = [](const std::vector<kestrel_ui::MenuRow>& rows) {
            std::string s;
            for (const auto& r : rows) s += (s.empty() ? "" : ", ") + r.name;
            return s;
        };
        const std::string reception = ", Narrow Filter, Weak Signal Assist, Fade Hold";
        CHECK(names(kestrel_ui::analog_rows(1, caps)) == "Receiver, Channel, Frequency, Fine Tune, Gain" + reception);
        caps.hold_antenna = true;
        CHECK(names(kestrel_ui::analog_rows(1, caps)) == "Receiver, Channel, Frequency, Fine Tune, Antenna, Gain" + reception);
        caps.diversity = true;
        CHECK(names(kestrel_ui::analog_rows(1, caps)) ==
              "Receiver, Channel, Frequency, Fine Tune, Antenna, Diversity, Gain" + reception);
        caps.fusion = true;    // the pair stream's image installed: Antennas
        CHECK(names(kestrel_ui::analog_rows(1, caps)) ==
              "Receiver, Channel, Frequency, Fine Tune, Antenna, Diversity, Antennas, Gain" + reception);
        caps.fusion = false;
        CHECK(names(kestrel_ui::analog_rows(6, caps)) == "Signal, Antenna Use, Drops, Colour Burst");
        const std::string video = names(kestrel_ui::analog_rows(0, caps));
        CHECK(video.find("Hue") != std::string::npos);
        caps.hue = false;
        CHECK(names(kestrel_ui::analog_rows(0, caps)).find("Hue") == std::string::npos);
        CHECK(video.rfind("Reset Picture") == video.size() - std::strlen("Reset Picture"));
        CHECK(video.find("Black Level, White Level, Highlights, Colour Temperature, Tint, Level Colour Fix, Sharpness") !=
              std::string::npos);
        CHECK(video.find("Aspect Ratio, Display, Preset, Save Preset, Load Preset, Reset Picture") != std::string::npos);
    }
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::printf("analog_rows_test: OK\n");
    return 0;
}
