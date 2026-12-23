#pragma once
// Which AR9311 receiver this is, in one place. One runtime serves the
// Ascent VRX (Gnd485), the Ascent Goggles CX10 (Gnd401), the
// SteadyDigital and the HGLRC Draco, another the P1 ground units (the
// VR04 HD and HD Pro goggles, the Nano VRX), and their wiring differs, so
// the device tree names the board and this is the only code that reads
// that name: the panel, the
// screen and the sync code ask here instead of each checking the
// compatible list (or the model string) for itself. A board with no row
// here is Unknown, and code reading the facts treats it as it treated a
// board it did not know before.

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace bsp {

enum class AscentBoard { Unknown, Gnd485, Gnd401, SteadyDigital, Draco, P1Goggle, P1GogglePro };

struct AscentBoardFacts {
    AscentBoard board;
    const char *name;       // for logs: "gnd401"
    const char *compatible; // the device tree's name for it, "" if none
    // A built-in panel that sends no EDID ID is still one fixed screen:
    // the ID its calibration profile and Refresh Sync choice are kept
    // under. "" where the screen names itself by EDID (or is unknown).
    const char *fixed_screen_id;
    // Whether Refresh Sync FOLLOW may trim this panel's pixel clock.
    // False: the trim is held at 0 and FOLLOW is never tried or offered.
    bool pixel_clock_trim;
};

// The Gnd401's panel is fixed (1920x1080 at 60 Hz, fed over BT.1120
// through a bridge) and sends no EDID ID, so it keeps its profile under
// a fixed ID. Trimming the VO pixel clock slewed that bridge out of
// lock - picture gone, link alive - so its clock is never trimmed.
// The VR04 goggles' panels are fixed the same way (1920x1080 at 60 Hz over
// DSI, no EDID). The HD's is on the SoC's DSI itself: calibration may try
// FOLLOW. The HD Pro's is behind a GM8773C bridge, which nobody has seen
// take a trimmed clock: not trimmed, as the CX10's, until one has.
inline constexpr AscentBoardFacts kAscentBoards[] = {
    {AscentBoard::Unknown, "unknown", "", "", true},
    {AscentBoard::Gnd485, "gnd485", "caddx,ascent-gnd485", "", true},
    {AscentBoard::Gnd401, "gnd401", "caddx,ascent-f401", "cx10-f401", false},
    {AscentBoard::SteadyDigital, "steadydigital", "skyzone,steadydigital", "", true},
    {AscentBoard::Draco, "draco", "hglrc,draco-vrx", "", true},
    {AscentBoard::P1Goggle, "p1-goggle", "betafpv,p1-goggle", "vr04-hd", true},
    {AscentBoard::P1GogglePro, "p1-goggle-pro", "betafpv,p1-goggle-pro", "vr04-hd-pro", false},
};

constexpr AscentBoardFacts ascent_board_facts(AscentBoard board) {
    for (const AscentBoardFacts &facts : kAscentBoards)
        if (facts.board == board)
            return facts;
    return kAscentBoards[0];
}

// The board a device-tree compatible list names: NUL-separated, most
// specific first, so the first entry with a row above is the board.
// Anything else in the list (the SoC's own compatibles) is not a board.
inline AscentBoard ascent_board_of(std::string_view compatible_list) {
    for (size_t at = 0; at < compatible_list.size();) {
        const size_t end = compatible_list.find('\0', at);
        const std::string_view entry =
            compatible_list.substr(at, (end == std::string_view::npos ? compatible_list.size() : end) - at);
        for (const AscentBoardFacts &facts : kAscentBoards)
            if (facts.board != AscentBoard::Unknown && entry == facts.compatible)
                return facts.board;
        if (end == std::string_view::npos)
            break;
        at = end + 1;
    }
    return AscentBoard::Unknown;
}

// This unit's board, read once. No device tree (a host build, a test):
// Unknown, as a board with no row here reads.
inline AscentBoardFacts ascent_board() {
    static const AscentBoardFacts facts = [] {
        std::ifstream file("/proc/device-tree/compatible", std::ios::binary);
        const std::string list((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        return ascent_board_facts(ascent_board_of(list));
    }();
    return facts;
}

} // namespace bsp
