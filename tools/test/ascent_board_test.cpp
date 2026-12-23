// Host test of bsp/ascent_board.hpp: the one place that says which
// AR9311 receiver this is, from the device tree's compatible list.
#include <cstdio>
#include <string>

#include "bsp/ascent_board.hpp"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fails++;                                                                                                   \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                                                           \
        }                                                                                                              \
    } while (0)

using bsp::AscentBoard;

// A compatible list as /proc/device-tree/compatible holds it.
static std::string list(const char *first, const char *second = "artosyn,ar9311") {
    return std::string(first) + '\0' + second + '\0';
}

int main() {
    CHECK(bsp::ascent_board_of(list("caddx,ascent-gnd485")) == AscentBoard::Gnd485);
    CHECK(bsp::ascent_board_of(list("caddx,ascent-f401")) == AscentBoard::Gnd401);
    CHECK(bsp::ascent_board_of(list("skyzone,steadydigital")) == AscentBoard::SteadyDigital);
    CHECK(bsp::ascent_board_of(list("hglrc,draco-vrx")) == AscentBoard::Draco);
    // The Pro's name starts with the HD's: each its own.
    CHECK(bsp::ascent_board_of(list("betafpv,p1-goggle", "artosyn,proxima-9311")) == AscentBoard::P1Goggle);
    CHECK(bsp::ascent_board_of(list("betafpv,p1-goggle-pro", "artosyn,proxima-9311")) == AscentBoard::P1GogglePro);
    CHECK(bsp::ascent_board_of(list("betafpv,p1-nano-vrx", "artosyn,proxima-9311")) == AscentBoard::Unknown);
    // The SoC's own compatibles, and boards with no row, are not a board.
    CHECK(bsp::ascent_board_of(list("artosyn,ar9311")) == AscentBoard::Unknown);
    CHECK(bsp::ascent_board_of("") == AscentBoard::Unknown);
    CHECK(bsp::ascent_board_of("caddx,ascent-f401") == AscentBoard::Gnd401); // no trailing NUL
    CHECK(bsp::ascent_board_of(list("caddx,ascent-f401x")) == AscentBoard::Unknown); // a prefix is not a match
    CHECK(bsp::ascent_board_of(list("artosyn,ar9311", "caddx,ascent-f401")) == AscentBoard::Gnd401);

    // The facts each board is known by, and Unknown's.
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::Gnd401).name) == "gnd401");
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::Gnd401).compatible) == "caddx,ascent-f401");
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::Unknown).compatible).empty());
    // The Gnd401's built-in panel: a fixed screen ID (it sends no EDID
    // ID) and no pixel-clock trim. The others name their screen by EDID
    // and may trim.
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::Gnd401).fixed_screen_id) == "cx10-f401");
    CHECK(!bsp::ascent_board_facts(AscentBoard::Gnd401).pixel_clock_trim);
    // The VR04 goggles' panels too, each its own ID; only the HD's, with no
    // bridge before it, may be trimmed.
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::P1Goggle).fixed_screen_id) == "vr04-hd");
    CHECK(bsp::ascent_board_facts(AscentBoard::P1Goggle).pixel_clock_trim);
    CHECK(std::string(bsp::ascent_board_facts(AscentBoard::P1GogglePro).fixed_screen_id) == "vr04-hd-pro");
    CHECK(!bsp::ascent_board_facts(AscentBoard::P1GogglePro).pixel_clock_trim);
    for (AscentBoard board : {AscentBoard::Unknown, AscentBoard::Gnd485, AscentBoard::SteadyDigital, AscentBoard::Draco}) {
        CHECK(std::string(bsp::ascent_board_facts(board).fixed_screen_id).empty());
        CHECK(bsp::ascent_board_facts(board).pixel_clock_trim);
    }
    if (fails)
        return 1;
    std::printf("ascent_board: ok\n");
    return 0;
}
