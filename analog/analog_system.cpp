#include "analog/analog_system.hpp"

#include "base/shell.hpp"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <regex>
#include <sstream>
#include <vector>

namespace analog {
namespace {

std::string read_file(const std::string& path) {
    std::ifstream f(path);
    if (!f) return std::string();
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}
std::string trim(std::string s) {
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace((unsigned char)s[i])) i++;
    return s.substr(i);
}
bool write_file(const std::string& path, const std::string& v) {
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return false;
    // An empty value is written as a newline: writing nothing to a sysfs file
    // leaves it as it is.
    const std::string out = v.empty() ? std::string("\n") : v;
    const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    return fclose(f) == 0 && ok;
}
bool exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

// All whitespace out and the "freq" list emptied: what must not change.
std::string flat(const std::string& s) {
    std::string t;
    for (char c : s) if (!std::isspace((unsigned char)c)) t += c;
    return std::regex_replace(t, std::regex("\"freq\":\\[[0-9,]*\\]"), "\"freq\":[]");
}

void record_governors(SystemState& st, const SystemPaths& p) {
    DIR* d = opendir(p.cpufreq.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        if (std::string(e->d_name).rfind("policy", 0) != 0) continue;
        const std::string g = p.cpufreq + "/" + e->d_name + "/scaling_governor";
        if (exists(g)) st.governors.emplace_back(g, trim(read_file(g)));
    }
    closedir(d);
}
void set_governors(const SystemState& st) {
    for (auto& g : st.governors) write_file(g.first, "performance");
}

// The bus the radio's USB device is on (vendor:product 1d6b:8030 or
// 4152:8030): the kernel numbers the host controllers in the order their
// drivers come up, not the same at every boot. "" if not found.
std::string radio_usb_bus(const SystemPaths& p) {
    DIR* d = opendir(p.usb_devices.c_str());
    if (!d) return std::string();
    std::string bus;
    while (dirent* e = readdir(d)) {
        const std::string dev = p.usb_devices + "/" + e->d_name;
        const std::string id = trim(read_file(dev + "/idVendor")) + ":" + trim(read_file(dev + "/idProduct"));
        if (id == "1d6b:8030" || id == "4152:8030") { bus = trim(read_file(dev + "/busnum")); break; }
    }
    closedir(d);
    return bus;
}

// A /proc/interrupts line of the radio's USB: dwc3, or the host controller of
// its bus (usb1 where it was not found).
bool radio_irq_line(const std::string& line, const std::string& bus) {
    if (line.find("dwc3") != std::string::npos) return true;
    const std::string k = "hcd:usb" + (bus.empty() ? std::string("1") : bus);
    const size_t at = line.find(k);
    if (at == std::string::npos) return false;
    const size_t e = at + k.size();
    return e >= line.size() || !std::isdigit((unsigned char)line[e]);
}

// The core for the radio's USB interrupt with an image, as AnalogAscention's
// ctl places it: the pair stream's on core 0 (its decoder and middle stage
// have cores 1 and 2), the DMA stream's on core 2 (the reader keeps core 3),
// the CPU path's on core 3.
const char* radio_irq_mask(const std::string& image, const SystemPaths& p) {
    return image == p.image_fuse ? "1" : image == p.image_dma ? "4" : "8";
}

// The radio's USB interrupts (8000 a second) by the image (radio_irq_mask),
// the memory card, 2D engine and video codec to core 1: core 0 belongs to the
// receiver's tracking thread (AnalogAscention measured twice the dropped
// blocks with a recording's interrupts on core 0).
void record_irqs(SystemState& st, const SystemPaths& p, const std::string& image) {
    const std::string bus = radio_usb_bus(p);
    std::ifstream f(p.interrupts);
    std::string line;
    while (std::getline(f, line)) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string irq = trim(line.substr(0, colon));
        if (irq.empty() || !std::isdigit((unsigned char)irq[0])) continue;
        const char* mask = nullptr;
        if (radio_irq_line(line, bus)) mask = radio_irq_mask(image, p);
        else for (const char* n : {"dw-mci", "rga2", "rkvenc", "rkvdec", "vepu", "vdpu"})
            if (line.find(n) != std::string::npos) { mask = "2"; break; }
        if (!mask) continue;
        const std::string a = p.irq_dir + "/" + irq + "/smp_affinity";
        if (!exists(a)) continue;
        st.irqs.emplace_back(a, trim(read_file(a)) + " " + mask);
    }
}
void move_irqs(const SystemState& st) {
    for (auto& i : st.irqs) write_file(i.first, i.second.substr(i.second.find(' ') + 1));
}


// SystemState in state_dir, one value a line: "fwpath<TAB>value",
// "governor<TAB>file<TAB>value", "irq<TAB>file<TAB>value mask". Written whole
// (a temporary file renamed over it), read back only when complete.
std::string saved_path(const SystemPaths& p) { return p.state_dir + "/" + p.saved_name; }
bool save_state(const SystemState& st, const SystemPaths& p) {
    std::string out = "fwpath\t" + st.fwpath + "\n";
    for (auto& g : st.governors) out += "governor\t" + g.first + "\t" + g.second + "\n";
    for (auto& i : st.irqs) out += "irq\t" + i.first + "\t" + i.second + "\n";
    const std::string f = saved_path(p), tmp = f + ".tmp";
    if (!write_file(tmp, out)) { unlink(tmp.c_str()); return false; }
    return rename(tmp.c_str(), f.c_str()) == 0;
}
bool load_state(SystemState& st, const SystemPaths& p) {
    std::ifstream f(saved_path(p));
    if (!f) return false;
    SystemState s;
    std::string line;
    while (std::getline(f, line)) {
        std::vector<std::string> v(1);   // (a value may be empty: "fwpath<TAB>")
        for (char c : line) {
            if (c == '\t') v.emplace_back();
            else v.back() += c;
        }
        if (v.size() == 2 && v[0] == "fwpath") { s.fwpath = v[1]; s.fwpath_saved = true; }
        else if (v.size() == 3 && v[0] == "governor") s.governors.emplace_back(v[1], v[2]);
        else if (v.size() == 3 && v[0] == "irq") s.irqs.emplace_back(v[1], v[2]);
    }
    if (!s.fwpath_saved) return false;
    st = s;
    return true;
}

// What enter() changes, as it is before: from state_dir if a session that did
// not leave() saved it there (the box is still as that one left it), else from
// the box, saved there before anything changes. Once: an enter() after an
// enter() without leave() keeps what the first saved.
std::string record(SystemState& st, const SystemPaths& p, const std::string& image) {
    if (st.fwpath_saved) return std::string();
    if (load_state(st, p)) {
        fprintf(stderr, "analog: %s is there - an analog session ended without putting the system back; "
                        "its values are the ones put back\n", saved_path(p).c_str());
        return std::string();
    }
    st.fwpath = trim(read_file(p.fw_path));
    st.fwpath_saved = true;
    record_governors(st, p);
    record_irqs(st, p, image);
    if (!save_state(st, p)) {
        st = SystemState();
        return "could not write " + saved_path(p);
    }
    return std::string();
}

void restore_cpu(SystemState& st) {
    for (auto& i : st.irqs) write_file(i.first, i.second.substr(0, i.second.find(' ')));
    for (auto& g : st.governors) write_file(g.first, g.second);
    st.irqs.clear();
    st.governors.clear();
}

void restore_fwpath(SystemState& st, const SystemPaths& p) {
    if (st.fwpath_saved) write_file(p.fw_path, st.fwpath);
    st.fwpath_saved = false;
}

}  // namespace

void radio_irq_for(SystemState& st, const std::string& image, const SystemPaths& p) {
    const std::string bus = radio_usb_bus(p);
    std::ifstream f(p.interrupts);
    std::string line;
    while (std::getline(f, line)) {
        const size_t colon = line.find(':');
        if (colon == std::string::npos || !radio_irq_line(line, bus)) continue;
        const std::string a = p.irq_dir + "/" + trim(line.substr(0, colon)) + "/smp_affinity";
        for (auto& i : st.irqs)
            if (i.first == a) {
                i.second = i.second.substr(0, i.second.find(' ')) + " " + radio_irq_mask(image, p);
                write_file(a, radio_irq_mask(image, p));
            }
    }
}

std::string radio_image(const SystemPaths& p) {
    return !p.image_dma.empty() && exists(p.firmware_dir + "/" + p.image_dma) ? p.image_dma : p.image;
}

bool dma_stream(const SystemPaths& p) { return radio_image(p) == p.image_dma; }

bool fusion_installed(const SystemPaths& p) {
    return !p.image_fuse.empty() && exists(p.firmware_dir + "/" + p.image_fuse) && dma_stream(p);
}

bool installed(const SystemPaths& p) {
    return exists(p.firmware_dir + "/" + radio_image(p)) && exists(p.hd_config) && access(p.bringup.c_str(), X_OK) == 0;
}

std::string make_radio_config(const std::string& src, const std::string& dst, int start_khz) {
    const std::string s = read_file(src);
    if (s.empty()) return src + " could not be read";
    const std::regex key("\"freq\"\\s*:");
    const auto n = std::distance(std::sregex_iterator(s.begin(), s.end(), key), std::sregex_iterator());
    if (n == 0) return src + " has no \"freq\" list";
    if (n > 1) return src + " has more than one \"freq\"";
    std::smatch m;
    if (!std::regex_search(s, m, std::regex("\"freq\"\\s*:\\s*\\[[\\s0-9,]*\\]")))
        return src + ": \"freq\" is not a list of numbers";
    const std::string out = m.prefix().str() + "\"freq\": [" + std::to_string(start_khz) + "]" + m.suffix().str();
    if (flat(s) != flat(out)) return "made from " + src + ", but it differs from it in more than the channel list";
    if (out.size() > 16384) return "made from " + src + ", but larger than 16 KiB";
    const std::string tmp = dst + ".tmp";
    {
        std::ofstream f(tmp);
        if (!(f << out)) return "could not write " + tmp;
    }
    if (rename(tmp.c_str(), dst.c_str()) != 0) return "could not write " + dst;
    return std::string();
}

std::string enter(SystemState& st, int start_khz, const SystemPaths& p, const std::string& image_asked) {
    if (!installed(p)) return "the analog radio image is not installed";
    mkdir(p.state_dir.c_str(), 0755);
    const std::string why = make_radio_config(p.hd_config, p.state_dir + "/" + p.config_name, start_khz);
    if (!why.empty()) return "radio config: " + why;
    const std::string image = image_asked.empty() ? radio_image(p) : image_asked;
    const std::string saved = record(st, p, image);
    if (!saved.empty()) {
        unlink((p.state_dir + "/" + p.config_name).c_str());
        return "saving the system's settings: " + saved;
    }
    // The firmware loader looks in its one extra directory first, then in
    // /lib/firmware: the config made now is found there, the image in
    // /lib/firmware.
    write_file(p.fw_path, p.state_dir);
    const std::string r = reload(image, p);
    if (!r.empty()) {
        leave(st, p);
        return r;
    }
    set_governors(st);
    move_irqs(st);
    return std::string();
}

std::string reload(const std::string& image, const SystemPaths& p) {
    const std::string cmd = "BB_FW=" + image + " BB_CFG=" + p.config_name + " " + p.bringup +
                            " < /dev/null > " + p.radio_log + " 2>&1";
    const int rc = run_shell(cmd.c_str());
    if (rc != 0 || trim(read_file(p.fw_name)) != image)
        return "the radio did not come up with " + image + " (see " + p.radio_log + ")";
    return std::string();
}

bool recover(bool reload_radio, const SystemPaths& p) {
    if (!exists(saved_path(p))) return false;
    SystemState st;
    load_state(st, p);
    fprintf(stderr, "analog: %s is there - the last kestrel-gnd stopped in ANALOG without putting the system back; "
                    "put back now\n", saved_path(p).c_str());
    restore_cpu(st);
    restore_fwpath(st, p);
    unlink((p.state_dir + "/" + p.config_name).c_str());
    unlink(saved_path(p).c_str());
    const std::string fw = trim(read_file(p.fw_name));
    if (reload_radio && (fw == p.image || fw == p.image_dma || fw == p.image_fuse)) {
        const std::string cmd = p.bringup + " < /dev/null > " + p.radio_log + " 2>&1";
        if (run_shell(cmd.c_str()) != 0)
            fprintf(stderr, "analog: the radio did not come back with its normal firmware (see %s)\n",
                    p.radio_log.c_str());
    }
    return true;
}

std::string leave(SystemState& st, const SystemPaths& p, bool wait_for_radio) {
    if (!st.fwpath_saved) load_state(st, p);   // (a session of a kestrel-gnd before this one)
    restore_cpu(st);
    restore_fwpath(st, p);
    unlink((p.state_dir + "/" + p.config_name).c_str());
    unlink(saved_path(p).c_str());
    const std::string cmd = p.bringup + " < /dev/null > " + p.radio_log + " 2>&1";
    if (!wait_for_radio) {
        // In the background, without kestrel-gnd's descriptors (run_shell): it
        // outlives the process. bb_only.sh takes its lock, so a bring-up asked
        // for meanwhile (the next kestrel-gnd's) waits for it.
        if (run_shell((cmd + " &").c_str()) != 0) return "the radio's reload did not start";
        return std::string();
    }
    if (run_shell(cmd.c_str()) != 0) return "the radio did not come back with its normal firmware (see " + p.radio_log + ")";
    return std::string();
}

}  // namespace analog
