#pragma once
// The analog 5.8 GHz receiver: this VRX's own radio running AnalogAscention's
// analog image, its engine demodulating in-process. The box is either an HD
// receiver (the AR8030 link) or an analog one; this part says which, and
// carries the analog receiver's state and settings.
#include <cstdint>

#include "system/gnd/analog_options.hpp"
#include "system/part.hpp"

namespace gnd {

// AnalogState::mode
enum AnalogMode { ANALOG_OFF = 0, ANALOG_ENTERING, ANALOG_ON, ANALOG_LEAVING };

inline constexpr int kAnalogSearchMax = 96;

// The engine in third_party/analogascention, as SYSTEM > ANALOG RECEIVER >
// Version shows it: its name on screen and its release (moved with the copy).
inline constexpr const char* kAnalogEngineName = "Analog Ascention";
inline constexpr const char* kAnalogEngineVersion = "0.1.0-beta10";

struct AnalogState {
    bool installed = false;     // the analog radio image is on the box
    int mode = ANALOG_OFF;      // AnalogMode
    int freq_mhz = 0;           // tuned
    bool locked = false;        // a picture is locked
    bool pal = false;           // its standard
    int antenna = 0;            // the chain of the last frame: 0 A, 1 B
    bool can_hold_antenna = false;
    bool can_diversity = false; // its radio image can switch the antenna per line (RADIO > Diversity)
    bool can_fusion = false;    // the pair stream's radio image is installed with the DMA stream's (RADIO > Antennas)
    bool fusion = false;        // the two-antenna pair stream runs now (Antennas FUSION)
    float cn_db = 0;            // carrier to noise
    int quality = 0;            // 0..100, from cn_db (the HUD's bar)
    uint64_t lock_losses = 0;
    uint64_t blocks_dropped = 0;  // the radio's sample stream: blocks the host did not keep up with
    // The search (the analog channel page): every channel of the table
    // measured, then the strongest checked for a picture.
    bool search_active = false;
    bool search_finished = false;
    int search_done = 0, search_total = 0;
    uint8_t level[kAnalogSearchMax] = {0};   // 0..100 per channel of the table, in its order
    uint8_t picture[kAnalogSearchMax] = {0}; // 1: a lockable picture found there
    // Its settings, as it holds them (the menu shows these).
    int ant_mode = 0;           // 0 auto, 1 A, 2 B
    int standard = 0;           // 0 auto, 1 NTSC, 2 PAL
    int sharpness = 2;          // 0 soft .. 3 crisp
    bool noise_reduction = true;
    bool colour = true;
    int opt[kAnalogOptCount];   // the rest of them (analog_options.hpp), by AnalogOpt
    // The signal in more detail (RADIO's SIGNAL rows).
    int gain_now = 0;           // the radio's gain in use
    int ant_a_pct = -1;         // how much of the last few seconds came from antenna A (-1: not known)
    int steady_pct = 0;         // how steadily the picture holds its sync: 100 no line lock lost lately, 0 no picture
    uint64_t frames_lost = 0;   // stream frames the radio sent that never came
    bool burst_locked = false;  // the colour decoder holds the burst
    float sc_off_hz = 0;        // the camera's subcarrier against the receiver's clock
    // RADIO > Diagnostic Capture: 0 none yet, 1 capturing, 2 saved (diag_file), 3 failed (diag_file says why)
    int diag = 0;
    char diag_file[64] = {0};
    char error[64] = {0};       // why the last switch failed ("" = it did not)
    uint8_t presets_saved = 0;  // VIDEO's presets holding a picture: bit n-1 for preset n
    AnalogState() { for (int i = 0; i < kAnalogOptCount; i++) opt[i] = kAnalogOpts[i].def; }
};

class Analog : public Part<AnalogState> {
public:
    // HD or analog: the radio restarts on the other, the picture is back in a
    // few seconds. Refused (state().error) while armed or recording - the
    // caller checks those.
    virtual void set_analog(bool on) = 0;
    virtual void tune(int mhz) = 0;
    virtual void set_antenna(int mode) = 0;          // 0 auto, 1 A, 2 B
    virtual void set_standard(int mode) = 0;         // 0 auto, 1 NTSC, 2 PAL
    virtual void set_sharpness(int level) = 0;       // 0 soft .. 3 crisp
    virtual void set_noise_reduction(bool on) = 0;
    virtual void set_colour(bool on) = 0;
    // GROUND UNIT > DISPLAY > No Signal (base::NoSignal): SNOW, IDLE SCREEN
    // (nothing to the screen, the HUD's idle screen instead) or LAST PICTURE.
    // The setting is the HUD's to save; this tells the running receiver.
    virtual void set_no_signal(int mode) = 0;
    // The channel page's search over the whole table (analog/channels.hpp's
    // order); the receiver tunes back when it ends or is cancelled.
    virtual void search() = 0;
    virtual void search_cancel() = 0;
    // The options of analog_options.hpp (AnalogOpt), each applied at once
    // and kept.
    virtual void set_option(int id, int value) { (void)id; (void)value; }
    // VIDEO > Reset Picture: the picture's options (kPictureOpts), Sharpness,
    // Noise Reduction and Colour back to their defaults.
    virtual void picture_reset() {}
    // VIDEO > Save Preset / Load Preset: the picture (kPresetOpts, Sharpness,
    // Noise Reduction and Colour) kept in preset n (1 .. 3), or set from it;
    // false: preset n holds none.
    virtual void preset_save(int n) { (void)n; }
    virtual bool preset_load(int n) { (void)n; return false; }
    // One second of the radio's raw samples and the engine's state, as one
    // .zip in the recordings folder, for a bug report (state().diag).
    virtual void diag_capture() {}
};

}  // namespace gnd
