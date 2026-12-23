// Host test of radio/ar8030_sky's video modes as an air unit lists them (its
// info's modes=, kestrel-air on the P1 Air): the list's modes it names, by the
// size and rate SET_CHN_RES asks for; what is asked for in place of one it
// does not run; and which of the list a goggle's Video Mode row offers
// (system/air/unit.hpp's video_mode_offered), listed or not.
//   cmake -DKESTREL_TESTS=ON ... && ctest -R sky_modes_test
#include <cstdio>
#include <cstring>

#include "radio/ar8030_sky.hpp"
#include "system/air/unit.hpp"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; std::printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int index_of(const char* name) {
    for (int i = 0; i < sky::kFpvModeCount; i++)
        if (!std::strcmp(sky::kFpvModes[i].name, name)) return i;
    return -1;
}
static uint32_t bit(const char* name) { return 1u << index_of(name); }

int main() {
    // The P1 Air's: 1080p60 and 720p90, or 1080p60 alone where its sensor
    // driver has no 720p modes; a list of the stock four and 864p120.
    CHECK(sky::modes_of("1920x1080@60,1280x720@90") == (bit("1080p60") | bit("720p90")));
    CHECK(sky::modes_of("1920x1080@60") == bit("1080p60"));
    CHECK(sky::modes_of("1280x720@60,1280x720@120,1920x1080@60,1920x1080@120,1536x864@120") ==
          (bit("720p60") | bit("720p100") | bit("1080p60") | bit("1080p100") | bit("864p120")));
    // By the rate asked for on the wire: 720p100 is 1280x720@120, not @100.
    CHECK(sky::modes_of("1280x720@100") == 0);
    // What the list has not, and what is not a mode, are left out; what
    // follows a rate is skipped.
    CHECK(sky::modes_of("2560x1440@30,junk,,1920x1080@60") == bit("1080p60"));
    CHECK(sky::modes_of("1920x1080@60:60") == bit("1080p60"));
    CHECK(sky::modes_of("") == 0);
    // Fields of view (fov=): by the size and rate asked for, as the list.
    {
        const auto f = sky::fov_of("1920x1080@60:100,1280x720@90:67,1280x720@120:67,1536x864@120:97");
        CHECK((int)f.size() == sky::kFpvModeCount);
        CHECK(f[index_of("1080p60")] == 100 && f[index_of("720p90")] == 67 && f[index_of("720p100")] == 67 &&
              f[index_of("864p120")] == 97 && f[index_of("1080p100")] == 0 && f[index_of("720p60")] == 0);
        // Not a percentage, not a mode, no figure: left out.
        const auto g = sky::fov_of("1920x1080@60:0,1280x720@60:101,1280x720@90,junk,2560x1440@30:50,1920x1080@120:80");
        for (int i = 0; i < sky::kFpvModeCount; i++) CHECK(g[i] == (i == index_of("1080p100") ? 80 : 0));
        CHECK(sky::fov_of("").size() == (size_t)sky::kFpvModeCount);
    }
    // 1080p120: the Lite+'s 1856x1044, not stock's 1920x1080 at 120; a bit
    // past the low sixteen, kept whole through to the row.
    {
        const int m = index_of("1080p120");
        CHECK(m >= 0 && sky::kFpvModes[m].need == 0x20000);
        CHECK(sky::modes_of("1920x1080@120") == bit("1080p100") && sky::modes_of("1856x1044@120") == bit("1080p120"));
        CHECK(sky::fov_of("1856x1044@120:97")[m] == 97);
        CHECK(!air::video_mode_offered(false, 0, 0xffff, m, sky::kFpvModes[m].need));
        CHECK(air::video_mode_offered(false, 0, 0x20000, m, sky::kFpvModes[m].need));
        CHECK(sky::kFpvModes[sky::default_fpv_mode_index()].need == 0);
    }

    // 720p50 and 1080p50: the Lites', by one bit; a list without them,
    // or a unit that says nothing of it is not offered them.
    for (const char* name : {"720p50", "1080p50"}) {
        const int m = index_of(name);
        CHECK(m >= 0 && sky::kFpvModes[m].need == 0x40000 && sky::kFpvModes[m].fps == 50);
        CHECK(!air::video_mode_offered(false, 0, 0x3ffff, m, sky::kFpvModes[m].need));
        CHECK(air::video_mode_offered(false, 0, 0x40000, m, sky::kFpvModes[m].need));
        CHECK(!air::video_mode_offered(true, bit("1080p60"), 0x40000, m, sky::kFpvModes[m].need));
    }
    CHECK(sky::modes_of("1280x720@50,1920x1080@50") == (bit("720p50") | bit("1080p50")));
    CHECK(sky::fov_of("1280x720@50:100,1920x1080@50:100")[index_of("1080p50")] == 100);
    // A P1 Air's list with them, and a GT Pro 4W's: offered by the list, nothing else added.
    const uint32_t p1_50 = sky::modes_of("1920x1080@60,1280x720@60,1280x720@90,1280x720@120,1920x1080@50,1280x720@50");
    CHECK(p1_50 == (bit("1080p60") | bit("720p60") | bit("720p90") | bit("720p100") | bit("1080p50") | bit("720p50")));
    const uint32_t gt = sky::modes_of("1920x1080@60,1280x720@60,1920x1080@50,1280x720@50");
    for (int m = 0; m < sky::kFpvModeCount; m++)
        CHECK(air::video_mode_offered(true, gt, 0x40000, m, sky::kFpvModes[m].need) == ((gt >> m & 1) != 0));

    // 720p90 is asked for at 90, on the wire as in the list.
    const int m90 = index_of("720p90");
    CHECK(m90 >= 0 && sky::kFpvModes[m90].w == 1280 && sky::kFpvModes[m90].h == 720 &&
          sky::kFpvModes[m90].fps == 90 && sky::kFpvModes[m90].need);

    // In place of a mode it does not run: the fastest it runs of that size,
    // else the default (1080p100) where it runs it, else the last it runs.
    const uint32_t p1 = sky::modes_of("1920x1080@60,1280x720@90");
    CHECK(sky::fallback_mode_index(p1, 1280, 720) == m90);               // its 720p100 or 720p60
    CHECK(sky::fallback_mode_index(p1, 1920, 1080) == index_of("1080p60")); // its 1080p100
    CHECK(sky::fallback_mode_index(p1, 1536, 864) == index_of("1080p60"));  // its 864p
    CHECK(sky::fallback_mode_index(bit("1080p100") | bit("720p60"), 1536, 864) == sky::default_fpv_mode_index());
    CHECK(sky::fallback_mode_index(bit("1080p60"), 1280, 720) == index_of("1080p60"));
    CHECK(sky::fallback_mode_index(0, 1920, 1080) == -1);

    // The Video Mode row: what the list says where there is one, whatever
    // the feature bits; the modes the features give where there is none.
    const int m864 = index_of("864p120"), m1080 = index_of("1080p60"), m100 = index_of("1080p100");
    const int m720 = index_of("720p100");
    const uint32_t need864 = sky::kFpvModes[m864].need, need90 = sky::kFpvModes[m90].need;
    CHECK(air::video_mode_offered(true, bit("1080p60"), 0, m1080, 0));
    CHECK(!air::video_mode_offered(true, bit("1080p60"), 0, m100, 0));
    CHECK(!air::video_mode_offered(true, bit("1080p60"), need864, m864, need864));
    CHECK(air::video_mode_offered(true, p1, 0, m90, need90));
    CHECK(!air::video_mode_offered(true, p1, need90, m720, 0));
    CHECK(air::video_mode_offered(false, 0, 0, m100, 0));
    CHECK(!air::video_mode_offered(false, 0, 0, m864, need864));
    CHECK(air::video_mode_offered(false, 0, need864, m864, need864));
    CHECK(!air::video_mode_offered(false, 0, 0, m90, need90));   // stock, the Lites
    CHECK(air::video_mode_offered(false, 0, need90, m90, need90));

    // 4:3 (VIDEO > Aspect Ratio): offered where its info lists it (4x3=), said
    // the others or not; and the mode the row goes to and back.
    const int s100 = index_of("4:3 1056p100"), s120 = index_of("4:3 1056p120"), s60 = index_of("4:3 1056p60");
    const int t120 = index_of("4:3 864p120"), u60 = index_of("4:3 720p60"), u100 = index_of("4:3 720p100"), u120 = index_of("4:3 720p120");
    const uint32_t lite_plus = sky::modes_of("1408x1056@100,1408x1056@120,1152x864@120,960x720@120");
    CHECK(lite_plus == (1u << s100 | 1u << s120 | 1u << t120 | 1u << u120));
    for (bool said : {false, true}) {
        CHECK(!air::video_mode_offered(said, 0, 0xffffffff, s120, sky::kFpvModes[s120].need));
        CHECK(air::video_mode_offered(said, lite_plus, air::kFeat4x3, s120, sky::kFpvModes[s120].need));
        CHECK(!air::video_mode_offered(said, lite_plus, air::kFeat4x3, s60, sky::kFpvModes[s60].need));
    }
    const auto list = sky::menu_modes();
    CHECK(list.size() == (size_t)sky::kFpvModeCount && list[m100].fps == 100 && list[m864].fps == 120 && list[s120].is_4x3());
    CHECK(list[m100].size == "1080p" && list[m864].size == "864p" && list[m90].size == "720p" && list[s120].size == "1080p");
    auto go = [&](int from, bool said, uint32_t modes, uint32_t features) {
        return air::mode_for_aspect(list, !list[from].is_4x3(), list[from].size,
                                    [&](int i) { return air::video_mode_offered(said, modes, features, i, list[i].need); });
    };
    // The Lite+: each size stays, at its fastest.
    const uint32_t f = air::kFeat4x3 | need864 | 0x100;
    CHECK(go(m100, false, lite_plus, f) == s120 && go(m864, false, lite_plus, f) == t120 && go(m720, false, lite_plus, f) == u120);
    CHECK(go(s100, false, lite_plus, f) == m100 && go(t120, false, lite_plus, f) == m864);
    // A P1 Air, which lists all of its modes.
    const uint32_t p143 = sky::modes_of("1920x1080@60,1280x720@60,1280x720@90,1280x720@120,1408x1056@60,960x720@60,960x720@90,960x720@100");
    CHECK(go(m1080, true, p143, 0) == s60 && go(m90, true, p143, 0) == u100 && go(u60, true, p143, 0) == index_of("720p100"));
    // 50 and 60 too (a later OS02K10 driver): listed, each by its rate, and
    // Aspect Ratio still goes to the size's fastest.
    const uint32_t lp50 = lite_plus | sky::modes_of("1408x1056@60,960x720@60,1408x1056@50,960x720@50");
    const int s50 = index_of("4:3 1056p50"), u50 = index_of("4:3 720p50");
    CHECK(lp50 == (lite_plus | 1u << s60 | 1u << u60 | 1u << s50 | 1u << u50));
    CHECK(list[s50].fps == 50 && list[s50].size == "1080p" && list[u50].size == "720p" && list[u50].is_4x3());
    CHECK(go(m100, false, lp50, f) == s120 && go(m720, false, lp50, f) == u120);
    // A size 4:3 has not (a GT Pro asked for 864p): the largest. No 4:3: none.
    CHECK(go(m864, false, sky::modes_of("1408x1056@60,960x720@60"), f) == s60);
    CHECK(go(m100, false, 0, 0) == -1);
    // A 4:3 rate the air unit has not goes to the same size at one it has.
    CHECK(sky::fallback_mode_index(sky::modes_of("1920x1080@60,1408x1056@60"), 1408, 1056) == s60);
    // A 16:9 mode it does not run never falls back to a 4:3 one while it runs another.
    CHECK(sky::fallback_mode_index(bit("1080p60") | bit("4:3 1056p120"), 1280, 720) == m1080);

    // cmd 0x05 byte 29 (sky::period_status): fpvOS flags, bit 3 the camera off
    // for heat (kestrel-air ground/reports.c); stock's byte 29 is the standby
    // field's high byte, whose bit 3 says nothing of the camera.
    {
        uint8_t p[34] = {};
        p[0] = 0x05; p[1] = 96; p[29] = 0x08 | 0x01;
        const auto f = sky::period_status(p, true);
        CHECK(f.camera_hot && f.low_power && f.temperature_valid && f.temperature_c == 96);
        p[29] = 0x01;
        CHECK(!sky::period_status(p, true).camera_hot);
        p[29] = 0x08; p[30] = 0;   // stock: 0x0800 = 2048, standby by the field, not the camera
        const auto s = sky::period_status(p, false);
        CHECK(!s.camera_hot && s.low_power);
    }

    std::printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
