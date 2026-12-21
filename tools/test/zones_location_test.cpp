// The zone the fpvOS Companion leaves for the goggle: after a flash taken only
// when none is set, from Sync time (FORCE='1') in place of the one set; saved,
// and its file removed either way - at start (load) and while running
// (take_location).
#include "region/settings.hpp"
#include "region/zones.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

static void check(bool ok, const char* what) {
    if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(1); }
    printf("ok: %s\n", what);
}

static void put(const std::string& path, const char* text) {
    FILE* f = fopen(path.c_str(), "w");
    check(f && fputs(text, f) >= 0 && fclose(f) == 0, "write the location file");
}

int main() {
    char dir[] = "zones-location-test-XXXXXX";
    check(mkdtemp(dir), "Create private test directory");
    const std::string loc = std::string(dir) + "/location";
    {
        Settings settings; settings.load(std::string(dir) + "/s1");
        put(loc, "TZ='CET-1CEST,M3.5.0,M10.5.0/3'\nZONE='Europe/Paris'\nCOUNTRY='FR'\n");
        zones::load(settings, loc.c_str());
        check(zones::selected() == zones::find("Europe/Paris"), "Not set: the flash's zone is taken");
        check(settings.get(region::setting::time_zone) == "Europe/Paris", "and saved");
        check(access(loc.c_str(), F_OK) != 0, "and its file removed");
        check(std::string(getenv("TZ")) == "CET-1CEST,M3.5.0,M10.5.0/3", "and applied");
        settings.flush();
    }
    {
        Settings settings; settings.load(std::string(dir) + "/s2");
        settings.set(region::setting::time_zone, std::string("America/Toronto"));
        put(loc, "TZ='CET-1CEST,M3.5.0,M10.5.0/3'\nZONE='Europe/Paris'\nCOUNTRY='FR'\n");
        zones::load(settings, loc.c_str());
        check(zones::selected() == zones::find("America/Toronto"), "Set: the pilot's zone stays");
        check(access(loc.c_str(), F_OK) != 0, "and the file is removed all the same");
        settings.flush();
    }
    {
        Settings settings; settings.load(std::string(dir) + "/s3");
        put(loc, "TZ='<+0530>-5:30'\nZONE='Mars/Olympus'\nCOUNTRY=''\n");
        zones::load(settings, loc.c_str());
        check(zones::selected() == -1 && settings.get(region::setting::time_zone).empty(), "A zone tzdata does not know is not taken");
        put(loc, "ZONE='Asia/Calcutta'\n");
        zones::load(settings, loc.c_str());
        check(zones::selected() == zones::find("Asia/Kolkata"), "An old name finds its zone");
        settings.flush();
    }
    {
        Settings settings; settings.load(std::string(dir) + "/s5");
        settings.set(region::setting::time_zone, std::string("America/Toronto"));
        put(loc, "TZ='CET-1CEST,M3.5.0,M10.5.0/3'\nZONE='Europe/Paris'\nCOUNTRY='FR'\nFORCE='1'\n");
        zones::load(settings, loc.c_str());
        check(zones::selected() == zones::find("Europe/Paris"), "Sync time at start: its zone replaces the pilot's");
        check(settings.get(region::setting::time_zone) == "Europe/Paris", "and is saved");
        check(access(loc.c_str(), F_OK) != 0, "and its file removed");
        settings.flush();
    }
    {
        Settings settings; settings.load(std::string(dir) + "/s6");
        zones::load(settings, (std::string(dir) + "/none").c_str());
        check(!zones::take_location(loc.c_str()), "Running, no file: nothing taken");
        put(loc, "TZ='CET-1CEST,M3.5.0,M10.5.0/3'\nZONE='Europe/Paris'\nCOUNTRY='FR'\n");
        const uint32_t gen = zones::generation();
        check(zones::take_location(loc.c_str()) && zones::selected() == zones::find("Europe/Paris"),
              "Running, not set: a flash's zone is taken at once");
        check(zones::generation() != gen && settings.get(region::setting::time_zone) == "Europe/Paris", "and saved");
        check(access(loc.c_str(), F_OK) != 0, "and its file removed");
        check(zones::apply_pending_tz() && std::string(getenv("TZ")) == "CET-1CEST,M3.5.0,M10.5.0/3", "and applied on the caller's thread");
        put(loc, "TZ='EST5EDT,M3.2.0,M11.1.0'\nZONE='America/Toronto'\nCOUNTRY='CA'\n");
        check(!zones::take_location(loc.c_str()) && zones::selected() == zones::find("Europe/Paris"),
              "Running, set: a flash's zone leaves the pilot's");
        check(access(loc.c_str(), F_OK) != 0, "and its file is removed all the same");
        put(loc, "TZ='EST5EDT,M3.2.0,M11.1.0'\nZONE='America/Toronto'\nCOUNTRY='CA'\nFORCE='1'\n");
        check(zones::take_location(loc.c_str()) && zones::selected() == zones::find("America/Toronto"),
              "Running, set: Sync time's zone replaces it");
        check(zones::selected_country() == zones::zone(zones::find("America/Toronto")).country, "and the country with it");
        put(loc, "TZ='EST5EDT,M3.2.0,M11.1.0'\nZONE='America/Toronto'\nCOUNTRY='CA'\nFORCE='1'\n");
        check(!zones::take_location(loc.c_str()), "The same zone again: nothing to tell the radio");
        put(loc, "TZ='<+0530>-5:30'\nZONE='Mars/Olympus'\nCOUNTRY=''\nFORCE='1'\n");
        check(!zones::take_location(loc.c_str()) && zones::selected() == zones::find("America/Toronto"),
              "Sync time from a zone tzdata does not know: the zone set stays");
        settings.flush();
    }
    {
        Settings settings; settings.load(std::string(dir) + "/s4");
        zones::load(settings, (std::string(dir) + "/none").c_str());
        check(zones::selected() == -1, "No file: still not set");
        settings.flush();
    }
    std::string cmd = std::string("rm -rf ") + dir;
    return system(cmd.c_str());
}
