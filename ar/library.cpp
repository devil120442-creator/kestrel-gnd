#include "ar/library.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ar {

namespace {
constexpr const char* kPrefix = "course-";

// The comment lines a course file starts with: its name and when it was recorded.
void read_header(const std::string& path, std::string* name, int64_t* recorded, double* best = nullptr) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (line[0] != '#') break;
        char* v = line + 1;
        while (*v == ' ') v++;
        if (!std::strncmp(v, "name ", 5)) {
            std::string s = v + 5;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
            *name = s;
        } else if (!std::strncmp(v, "recorded ", 9)) {
            *recorded = std::strtoll(v + 9, nullptr, 10);
        } else if (best && !std::strncmp(v, "best ", 5)) {
            const double b = std::strtod(v + 5, nullptr);
            if (b > 0 && b < 36000) *best = b;
        }
    }
    std::fclose(f);
}

int number_of(const std::string& id) {
    if (id.compare(0, std::strlen(kPrefix), kPrefix) != 0) return 0;
    return std::atoi(id.c_str() + std::strlen(kPrefix));
}
}  // namespace

double distance_m(double lat0, double lon0, double lat1, double lon1) {
    const double r = 6371000.0, p0 = lat0 * kDeg, p1 = lat1 * kDeg;
    const double dp = (lat1 - lat0) * kDeg, dl = (lon1 - lon0) * kDeg;
    const double a = std::sin(dp / 2) * std::sin(dp / 2) + std::cos(p0) * std::cos(p1) * std::sin(dl / 2) * std::sin(dl / 2);
    return 2 * r * std::atan2(std::sqrt(a), std::sqrt(1 - a));
}

CourseInfo describe(const std::vector<Gate>& gates) {
    CourseInfo c;
    c.gates = (int)gates.size();
    if (gates.empty()) return c;
    for (const Gate& g : gates) { c.lat += g.lat; c.lon += g.lon; }
    c.lat /= gates.size();
    c.lon /= gates.size();
    if (gates.size() > 1)
        for (size_t i = 0; i < gates.size(); i++) {
            const Gate& a = gates[i];
            const Gate& b = gates[(i + 1) % gates.size()];
            c.length_m += std::hypot(distance_m(a.lat, a.lon, b.lat, b.lon), b.height - a.height);
        }
    return c;
}

std::vector<CourseInfo> Library::list() const {
    std::vector<CourseInfo> out;
    DIR* d = opendir(dir_.c_str());
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        const std::string f = e->d_name;
        if (f.size() < 5 || f.compare(f.size() - 4, 4, ".txt") != 0 || f[0] == '.') continue;
        const std::string id = f.substr(0, f.size() - 4);
        std::vector<Gate> g;
        if (!load_course(path(id), &g) || g.empty()) continue;
        CourseInfo c = describe(g);
        c.id = id;
        c.name = id;
        read_header(path(id), &c.name, &c.recorded, &c.best_s);
        out.push_back(c);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const CourseInfo& a, const CourseInfo& b) { return number_of(a.id) < number_of(b.id); });
    return out;
}

std::vector<CourseInfo> Library::nearby(double lat, double lon, double radius_m) const {
    std::vector<CourseInfo> out;
    for (CourseInfo c : list()) {
        c.dist_m = distance_m(lat, lon, c.lat, c.lon);
        if (c.dist_m <= radius_m) out.push_back(c);
    }
    std::sort(out.begin(), out.end(), [](const CourseInfo& a, const CourseInfo& b) { return a.dist_m < b.dist_m; });
    return out;
}

bool Library::find(const std::string& id, CourseInfo* info) const {
    for (const CourseInfo& c : list())
        if (c.id == id) { *info = c; return true; }
    return false;
}

bool Library::load(const std::string& id, std::vector<Gate>* gates) const {
    if (id.empty() || id.find('/') != std::string::npos) return false;
    return load_course(path(id), gates) && !gates->empty();
}

std::string Library::add(const std::vector<Gate>& gates, int64_t now_s) {
    if (gates.empty()) return "";
    mkdir(dir_.c_str(), 0755);
    int n = 0;
    for (const CourseInfo& c : list()) n = std::max(n, number_of(c.id));
    const std::string id = kPrefix + std::to_string(n + 1);
    char header[96];
    std::snprintf(header, sizeof(header), "# name COURSE %d\n# recorded %lld\n", n + 1, (long long)now_s);
    if (!save_course(path(id), gates, header)) return "";
    return id;
}

bool Library::remove(const std::string& id) {
    if (id.empty() || id.find('/') != std::string::npos) return false;
    return std::remove(path(id).c_str()) == 0;
}

bool Library::set_best(const std::string& id, double best_s) {
    std::vector<Gate> g;
    if (best_s <= 0 || !load(id, &g)) return false;
    std::string name = id;
    int64_t recorded = 0;
    read_header(path(id), &name, &recorded);
    char header[160];
    std::snprintf(header, sizeof(header), "# name %s\n# recorded %lld\n# best %.3f\n", name.c_str(), (long long)recorded, best_s);
    return save_course(path(id), g, header);
}

bool Library::import(const std::string& old_file, int64_t now_s) {
    if (!list().empty()) return false;
    std::vector<Gate> g;
    if (!load_course(old_file, &g) || g.empty()) return false;
    return !add(g, now_s).empty();
}

}  // namespace ar
