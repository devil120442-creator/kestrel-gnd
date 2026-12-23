#pragma once
// The analog receiver's further settings, one table for all of them: what
// each is called in the settings file and in the menu, its range and its
// default, and how its value reads. The receiver keeps them (set_option,
// AnalogState::opt) and the menu's rows walk them (hud/analog_rows) - the
// same values on both sides, from here.
//
// Most follow AnalogAscention's own menu (0.1.0-beta3), with its ranges and
// defaults: the picture the engine decodes (aa_set_picture), its tuning and
// gain, and how the picture is placed and turned. The reception's (Diversity,
// Narrow Filter, Weak Signal Assist, Fade Hold), White Level, Colour
// Temperature, Tint and the presets follow its later menu (0.1.0-beta9), with
// the defaults it flies with, and Level Colour Fix its 0.1.0-beta10 (ON, as
// its receiver has it from then on). Display is its Display, LOW DELAY where
// Refresh Sync runs (its default by the screen since 0.1.0-beta10), and
// Antennas its SIGNAL > Antennas (SELECT, or FUSION's pair stream).
// RADIO has the radio's (Fine Tune, Gain, the reception's), the air unit's
// VIDEO tab the picture's while ANALOG, and the channel page's SCAN Search
// Bands.
#include <cstdio>

namespace gnd {

enum AnalogOpt {
    // CHANNEL
    kOptFineTune = 0,   // -4 AUTO (the channel's own), else -3 .. +3 MHz
    kOptSearchBands,    // 0 every band (88 channels), 1 the common six (48)
    // SIGNAL
    kOptGain,           // 0 AUTO, else a fixed level 1 .. 10
    kOptDiversity,      // how AUTO picks the antenna: 0 per 6 lines (first line's probe), 1 per 6 lines (last line's), 2 per line
    kOptNarrow,         // the narrow receive filter: 0 off, 1 AUTO (while the wide one loses the picture), 2 always
    kOptWeakAssist,     // 0 off, 1 AUTO (below about 15 dB only)
    kOptFadeHold,       // ms a fade or a lost lock shows the last picture: 0 off .. 1000
    kOptAntennas,       // 0 SELECT (the default), 1 FUSION: the two-antenna pair stream (experimental)
    // PICTURE (decoded in the engine, so recordings have it too)
    kOptBrightness,     // -30 .. 30, steps of 5
    kOptContrast,       // 50 .. 150 %, steps of 10
    kOptSaturation,     // 0 .. 200 %, steps of 10
    kOptHue,            // -30 .. 30 degrees, steps of 5 (NTSC)
    kOptGamma,          // -5 .. 5
    kOptBlackLevel,     // 0 AUTO (the standard's), 1 0 IRE, 2 7.5 IRE
    kOptWhiteLevel,     // 50 .. 150 IRE, steps of 5: the level shown as white
    kOptHighlights,     // 0 cut at 100 IRE, 1 rolled off, 2 rolled off more
    kOptColourTemp,     // -50 .. 50, steps of 5: - warmer, + cooler
    kOptTint,           // -50 .. 50, steps of 5: - greener, + more magenta
    kOptLevelFix,       // the fast decoder's level colour fix: 0 off, 1 on (the default)
    kOptFlip,           // upside down
    kOptAspect,         // 0 4:3 (the default), 1 16:9 (the whole screen), 2 ZOOM (4:3 filling the width)
    kOptDisplay,        // 0 WHOLE FIELDS, 1 LOW DELAY (the default): each field up as its rows come, where Refresh Sync holds
    kOptPreset,         // 1 .. 3: the preset Save Preset and Load Preset use
    // THE CHANNEL PAGE (the HUD's alone: the receiver only keeps it)
    kOptChannelView,    // 0 GRID (every channel, band by band), 1 SPECTRUM (the lanes on one frequency axis, the default)
    kAnalogOptCount
};

inline constexpr int kFineTuneAuto = -4;

struct AnalogOptInfo {
    const char* key;            // in the settings file
    const char* label;          // the menu's row
    int def, min, max, step;
    const char* const* names;   // the values by name (min .. max), or null: a number
    const char* unit;           // after a number
    const char* help;
};

namespace detail {
inline constexpr const char* kOffOn[] = {"OFF", "ON"};
inline constexpr const char* kBands[] = {"ALL 88", "COMMON 48"};
inline constexpr const char* kBlack[] = {"AUTO", "0 IRE", "7.5 IRE"};
inline constexpr const char* kHigh[] = {"CUT AT 100", "ROLL OFF", "STRONG"};
inline constexpr const char* kAspect[] = {"4:3", "16:9", "ZOOM"};
inline constexpr const char* kChanView[] = {"GRID", "SPECTRUM"};
inline constexpr const char* kDiversity[] = {"FRAME", "LAST LINE", "PER LINE"};
inline constexpr const char* kNarrow[] = {"OFF", "AUTO", "ALWAYS"};
inline constexpr const char* kOffAuto[] = {"OFF", "AUTO"};
inline constexpr const char* kPreset[] = {"1", "2", "3"};
inline constexpr const char* kDisplay[] = {"WHOLE FIELDS", "LOW DELAY"};
inline constexpr const char* kAntennas[] = {"SELECT", "FUSION"};
}  // namespace detail

inline constexpr AnalogOptInfo kAnalogOpts[kAnalogOptCount] = {
    {"analog_fine_tune", "Fine Tune", kFineTuneAuto, kFineTuneAuto, 3, 1, nullptr, " MHz",
     "Moves the receiver slightly off the channel. AUTO stays on it. A cheap VTX is often 1 to 3 MHz "
     "off its channel: if its picture is noisy or drops while the signal is strong, try a few steps "
     "each way and keep the cleanest."},
    {"analog_search_bands", "Search Bands", 0, 0, 1, 1, detail::kBands, nullptr,
     "What the channel page's SCAN measures: all 88 channels, or the 48 of bands A, B, E, F, R and L "
     "(quicker)."},
    {"analog_gain", "Gain", 0, 0, 10, 1, nullptr, nullptr,
     "How much the radio amplifies the signal. AUTO follows it all the time and suits almost "
     "everything. A fixed level (1 low to 10 high) only helps right next to a strong VTX, where it can "
     "overload."},
    {"analog_diversity", "Diversity", 2, 0, 2, 1, detail::kDiversity, nullptr,
     "How Antenna AUTO picks between the two antennas. PER LINE: both are checked in every line's "
     "pause and the better one takes the next line. FRAME and LAST LINE pick once every 6 lines, from "
     "the first or the last line's pause."},
    {"analog_narrow", "Narrow Filter", 1, 0, 2, 1, detail::kNarrow, nullptr,
     "A narrower receive filter holds a weak picture longer. AUTO narrows it only while the normal one "
     "is losing the picture, and widens it again as soon as the signal is back. ALWAYS keeps it narrow."},
    {"analog_weak_assist", "Weak Signal Assist", 1, 0, 1, 1, detail::kOffAuto, nullptr,
     "AUTO smooths the grain and the white sparkles of a weak signal (below about 15 dB). A strong "
     "picture is left exactly as it is."},
    {"analog_fade_hold", "Fade Hold", 1000, 0, 1000, 250, nullptr, " ms",
     "How long a short fade, or a lost lock, shows the last picture instead of the noise. OFF: the "
     "noise at once."},
    {"analog_antennas", "Antennas", 0, 0, 1, 1, detail::kAntennas, nullptr,
     "SELECT: the better antenna, line by line, as always. FUSION (experimental): both antennas read and "
     "decoded together, to ride through a fade of one; about three times the CPU, and not yet shown "
     "better than SELECT in flight. The radio restarts with another image: the picture is gone for a "
     "few seconds. Where the pair stream does not start, SELECT."},
    {"analog_brightness", "Brightness", 0, -30, 30, 5, nullptr, nullptr,
     "Lifts (+) or darkens (-) the whole picture evenly. 0: as the camera sends it."},
    {"analog_contrast", "Contrast", 100, 50, 150, 10, nullptr, " %",
     "Pulls dark and light further apart (above 100 %) or closer together (below). 100 %: as the "
     "camera sends it."},
    {"analog_saturation", "Saturation", 100, 0, 200, 10, nullptr, " %",
     "How strong the colours are: 100 % as the camera sends them, 0 % black and white, 200 % twice "
     "as vivid."},
    {"analog_hue", "Hue", 0, -30, 30, 5, nullptr, nullptr,
     "Shifts every colour: + towards green, - towards magenta. 0 follows the camera's own colour "
     "reference. NTSC cameras only: PAL corrects its colours itself."},
    {"analog_gamma", "Gamma", 0, -5, 5, 1, nullptr, nullptr,
     "Lightens (+) or darkens (-) the mid-tones while black and white stay put: + to see into "
     "shadows, - for more punch."},
    {"analog_black_level", "Black Level", 0, 0, 2, 1, detail::kBlack, nullptr,
     "Where the picture's black sits. AUTO follows the camera's standard (7.5 IRE on NTSC, 0 on "
     "PAL). Shadows crushed to black: try 0 IRE. Blacks look grey: try 7.5 IRE."},
    {"analog_white_level", "White Level", 100, 50, 150, 5, nullptr, " IRE",
     "Where the picture's white sits: 100 IRE by the standard. Bright parts blown out: raise it. "
     "The whole picture too dark: lower it."},
    {"analog_highlights", "Highlights", 1, 0, 2, 1, detail::kHigh, nullptr,
     "The brightest parts - sky, lights, the camera's white OSD text - often go past the camera's "
     "white. ROLL OFF squeezes them so their detail stays; STRONG squeezes more; CUT AT 100 clips them "
     "flat white, as a TV would."},
    {"analog_colour_temp", "Colour Temperature", 0, -50, 50, 5, nullptr, nullptr,
     "The white balance: - warmer (towards amber), + cooler (towards blue). 0: as the camera sends it."},
    {"analog_tint", "Tint", 0, -50, 50, 5, nullptr, nullptr,
     "The white balance's other axis: - towards green, + towards magenta. 0: as the camera sends it."},
    {"analog_level_fix", "Level Colour Fix", 1, 0, 1, 1, detail::kOffOn, nullptr,
     "Gives bright colours back as the camera sends them - pale walls, skin, yellow - which the radio "
     "otherwise loses or turns. PAL and NTSC. It fades out by itself on a weak signal. OFF: the colours "
     "of earlier versions."},
    {"analog_flip", "Flip", 0, 0, 1, 1, detail::kOffOn, nullptr,
     "Turns the picture upside down, for a camera mounted upside down."},
    {"analog_aspect", "Aspect Ratio", 0, 0, 2, 1, detail::kAspect, nullptr,
     "The picture's shape on the screen. 4:3: the camera's own, with bars at the sides. 16:9: "
     "stretched to fill the screen. ZOOM: 4:3 filling the screen's width, its top and bottom cut."},
    {"analog_display", "Display", 1, 0, 1, 1, detail::kDisplay, nullptr,
     "LOW DELAY: each field goes up while its rows are still coming in, so a row is on the screen about "
     "2 ms after the radio has it instead of a whole field (20 ms) later. Only where DISPLAY > Refresh "
     "Sync holds the screen in step with the camera, and not with Flip or while the screen is recorded: "
     "whole fields there. WHOLE FIELDS: each field shown once it is complete."},
    {"analog_preset", "Preset", 1, 1, 3, 1, detail::kPreset, nullptr,
     "Which of three stored pictures Save Preset and Load Preset use: one for each camera, or for "
     "day and dusk."},
    {"analog_channel_view", "Channel View", 1, 0, 1, 1, detail::kChanView, nullptr,
     "How the channel page lays the channels out. SPECTRUM: every channel on one frequency axis, a "
     "lane per band, so channels that clash line up. GRID: a row per band, its eight channels across, "
     "each with its frequency. VIEW at the page's bottom right switches."},
};

inline constexpr int kChannelViewGrid = 0, kChannelViewSpectrum = 1;

// The value as the menu shows it ("< ROLL OFF >", "< +2 MHz >").
inline void analog_opt_text(int id, int v, char* buf, size_t cap) {
    const AnalogOptInfo& o = kAnalogOpts[id];
    if (o.names) {
        const int i = v < o.min ? 0 : v > o.max ? o.max - o.min : v - o.min;
        snprintf(buf, cap, "< %s >", o.names[i]);
    } else if (id == kOptFineTune && v == kFineTuneAuto) {
        snprintf(buf, cap, "< AUTO >");
    } else if (id == kOptGain && v == 0) {
        snprintf(buf, cap, "< AUTO >");
    } else if (id == kOptFadeHold && v == 0) {
        snprintf(buf, cap, "< OFF >");
    } else if (o.min < 0) {
        snprintf(buf, cap, "< %+d%s >", v, o.unit ? o.unit : "");
    } else {
        snprintf(buf, cap, "< %d%s >", v, o.unit ? o.unit : "");
    }
}

// The picture's options, which VIDEO > Reset Picture puts back (with
// Sharpness, Noise Reduction and Colour, the receiver's own settings).
inline constexpr int kPictureOpts[] = {kOptBrightness, kOptContrast, kOptSaturation, kOptHue, kOptGamma,
                                       kOptBlackLevel, kOptWhiteLevel, kOptHighlights, kOptColourTemp, kOptTint,
                                       kOptLevelFix, kOptFlip, kOptAspect};
// What a preset holds (VIDEO > Save Preset / Load Preset): the picture's
// options but how it is placed and turned (Flip, Aspect Ratio: the camera's
// mounting and the screen's, not a look), with Sharpness, Noise Reduction and
// Colour.
inline constexpr int kPresetOpts[] = {kOptBrightness, kOptContrast, kOptSaturation, kOptHue, kOptGamma,
                                      kOptBlackLevel, kOptWhiteLevel, kOptHighlights, kOptColourTemp, kOptTint,
                                      kOptLevelFix};
inline constexpr int kPresetCount = 3;

}  // namespace gnd
