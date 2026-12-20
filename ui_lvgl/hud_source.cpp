#include "hud_source.hpp"
#include "hud_view.hpp"
#include "hud_changes.hpp"
#include "ui/clock.hpp"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <stdexcept>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace kestrel_ui {
namespace {
// HUD > Debug: once a second, how often the HUD changed and why, what each
// draw cost, and the CPU of both processes - a flight's log shows what the
// HUD renderer was asked to do and whether it kept up.
uint64_t proc_ticks(pid_t pid) {
    char path[32]; std::snprintf(path, sizeof path, "/proc/%d/stat", int(pid));
    FILE* f = std::fopen(path, "r"); if (!f) return 0;
    char buf[512]; const size_t n = std::fread(buf, 1, sizeof buf - 1, f); std::fclose(f); buf[n] = 0;
    const char* p = std::strrchr(buf, ')'); if (!p) return 0;
    unsigned long long ut = 0, st = 0;
    // after ") ": state(3) ... utime is field 14, stime 15
    if (std::sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) return 0;
    return ut + st;
}
std::pair<uint64_t, uint64_t> system_ticks() {   // busy, all
    FILE* f = std::fopen("/proc/stat", "r"); if (!f) return {0, 0};
    unsigned long long v[8] = {};
    const int k = std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    std::fclose(f); if (k < 5) return {0, 0};
    uint64_t all = 0; for (auto x : v) all += x;
    return {all - v[3] - v[4], all};
}
}  // namespace
namespace {
void drop_images(std::vector<lv_image_dsc_t>& images) {
    for (auto& image : images) { lv_image_cache_drop(&image); lv_image_header_cache_drop(&image); }
}
void images_for(std::vector<lv_image_dsc_t>& images, const HudBuffer& buffer, uint32_t slot) {
    const auto& layout = buffer.layout(); images.resize(layout.regions.size());
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& r = layout.regions[i]; auto& image = images[i]; image = {};
        image.header.magic = LV_IMAGE_HEADER_MAGIC; image.header.cf = LV_COLOR_FORMAT_ARGB8888;
        image.header.w = r.width; image.header.h = r.height; image.header.stride = r.width * 4;
        image.data_size = r.bytes(); image.data = buffer.region(slot, i);
    }
}
}
struct InlineHud::Impl {
    HudStyle style;
    int width, height;
    std::string assets;
    int scale = 10;
    bool arena = false;
    hud_place::Placement place;
    std::unique_ptr<HudRenderer> view;
    std::unique_ptr<HudBuffer> buffer;
    std::vector<lv_image_dsc_t> images;
    std::vector<uint8_t> previous;
    uint64_t revision = 0;
    uint32_t slot = 0;
    uint32_t changed = 0;
    std::array<hud_ipc::Rect, hud_ipc::max_regions> damage{};
    Impl(int w, int h, const std::string& a, HudStyle s) : style(s), width(w), height(h), assets(a),
        view(make_hud_renderer(style, w, h, assets, scale)), buffer(std::make_unique<HudBuffer>(view->layout())) {}
    ~Impl() { drop_images(images); }
};
InlineHud::InlineHud(int w, int h, const std::string& assets, HudStyle style) : impl_(std::make_unique<Impl>(w, h, assets, style)) {}
InlineHud::~InlineHud() = default;
void InlineHud::update(const HudData& data, uint64_t) {
    impl_->changed = 0; impl_->damage = {};
    auto wire = hud_ipc::encode(data);
    const bool moved = data.placement != impl_->place;
    if (wire == impl_->previous && !moved) return;
    if (data.text_scale != impl_->scale || (data.arena_style != 0) != impl_->arena || moved) {
        // A new scale (or ARENA, or place) is a new renderer and layout, as HudClient starts one.
        drop_images(impl_->images); impl_->images.clear();
        impl_->view.reset();
        impl_->scale = data.text_scale; impl_->arena = data.arena_style != 0; impl_->place = data.placement;
        impl_->view = make_hud_renderer(impl_->style, impl_->width, impl_->height, impl_->assets, impl_->scale, impl_->arena,
                                        impl_->place);
        impl_->buffer = std::make_unique<HudBuffer>(impl_->view->layout());
        impl_->previous.clear();
    }
    const uint32_t old_slot = impl_->slot;
    drop_images(impl_->images); impl_->slot = 1 - impl_->slot;
    impl_->view->render(data, *impl_->buffer, impl_->slot); images_for(impl_->images, *impl_->buffer, impl_->slot);
    for (size_t i = 0; i < impl_->view->layout().regions.size(); ++i) {
        const auto& r = impl_->view->layout().regions[i];
        auto& d = impl_->damage[i];
        d = impl_->previous.empty() ? hud_ipc::Rect{0, 0, r.width, r.height}
            : hud_ipc::changed_area(impl_->buffer->region(old_slot, i), impl_->buffer->region(impl_->slot, i), r.width, r.height);
        if (!d.empty()) impl_->changed |= 1u << i;
    }
    impl_->previous = std::move(wire); ++impl_->revision;
}
const hud_ipc::Layout& InlineHud::layout() const { return impl_->view->layout(); }
const lv_image_dsc_t* InlineHud::image(size_t i) const { return i < impl_->images.size() ? &impl_->images[i] : nullptr; }
uint64_t InlineHud::revision() const { return impl_->revision; }
uint32_t InlineHud::changed_regions() const { return impl_->changed; }
hud_ipc::Rect InlineHud::damage(size_t i) const { return i < impl_->damage.size() ? impl_->damage[i] : hud_ipc::Rect{}; }
size_t InlineHud::cache_bytes() const { return impl_->view->cache_bytes(); }
uint64_t InlineHud::rasters() const { return impl_->view->rasters(); }

struct HudClient::Impl {
    int width, height, scale, socket = -1;
    bool arena = false;
    hud_place::Placement place;
    // A text_scale (and ARENA) other than the renderer's, and since when it
    // has held: setup() of them, 0 none.
    int wanted_setup = 0;
    uint64_t wanted_since = 0;
    pid_t child = -1;
    std::string assets, executable;
    hud_ipc::Layout layout;
    std::unique_ptr<HudBuffer> buffer;
    std::vector<lv_image_dsc_t> images;
    std::vector<uint8_t> last_sent;
    std::vector<std::pair<uint32_t, uint64_t>> releases;
    uint64_t revision = 0, sequence = 0, sent = 0, accepted = 0, progress_at = 0, retry_at = 0;
    uint64_t restarts = 0, frames = 0;
    int front = -1;
    bool setup = false;
    uint32_t changed = 0;
    std::array<hud_ipc::Rect, hud_ipc::max_regions> damage{};
    hud_ipc::Frame stats;
    // HUD > Debug's once-a-second line (hud_changes).
    std::optional<HudData> trace_last;
    std::map<std::string, uint32_t> trace_why;
    uint64_t trace_at = 0, trace_sent = 0, trace_drawn = 0, trace_changed = 0, trace_render = 0, trace_render_max = 0;
    uint64_t trace_gnd = 0, trace_hud = 0, trace_busy = 0, trace_all = 0;
    pid_t trace_child = -1;
    void trace(const HudData& data, uint64_t now);
    // Renderers asked to end and not yet reaped. stop() never waits for one:
    // a renderer stuck in the kernel (D state, under memory pressure) cannot
    // exit until it leaves it, and a wait here would hold the UI as long.
    struct Dying { pid_t pid; uint64_t since; bool killed; };
    std::vector<Dying> dying;
    Impl(int w, int h, std::string a, std::string e, int s, bool ar, hud_place::Placement p)
        : width(w), height(h), scale(std::clamp(s, 5, 20)), arena(ar), place(p), assets(std::move(a)), executable(std::move(e)),
        metrics(executable.size() >= 7 && executable.compare(executable.size() - 7, 7, "-vector") == 0) { start(); }
    // HudData::metrics is the vector HUD's alone: the canopy (and ARENA)
    // draw from the panels' content. Sent to the canopy renderer they only
    // made it draw the same pixels again - in the 12-18 flight, PACK,
    // CURRENT, SPEED and ALTITUDE changes were most of its 13-19 draws a
    // second, ~50% of a core.
    bool metrics = false;
    HudData without_metrics;
    // One number for a renderer's setup: its scale, ARENA and place.
    static int setup_of(int tenths, bool arena, hud_place::Placement p) {
        return ((tenths * 2 + (arena ? 1 : 0)) * 64 + (p.inset + 32)) * 64 + (p.height + 32);
    }
    ~Impl() {
        stop();
        // At exit, a short wait; whatever is left is init's to reap.
        for (int i = 0; i < 50 && !dying.empty(); ++i) { reap(monotonic_us()); if (!dying.empty()) usleep(10000); }
    }
    // SIGTERM first; SIGKILL 200 ms later; reaped whenever it has gone.
    void reap(uint64_t now) {
        for (auto it = dying.begin(); it != dying.end();) {
            const pid_t r = waitpid(it->pid, nullptr, WNOHANG);
            if (r == it->pid || (r < 0 && errno == ECHILD)) { it = dying.erase(it); continue; }
            if (!it->killed && now - it->since > 200000) { kill(it->pid, SIGKILL); it->killed = true; }
            ++it;
        }
    }
    void stop() {
        drop_images(images); images.clear(); buffer.reset(); layout = {}; releases.clear();
        front = -1; setup = false; last_sent.clear(); sent = accepted = 0;
        if (socket >= 0) { close(socket); socket = -1; }
        if (child > 0) {
            kill(child, SIGTERM);
            dying.push_back({child, monotonic_us(), false});
            reap(monotonic_us());
            child = -1;
        }
        ++revision;
    }
    // Spawned, not forked: fork() copies this whole process's memory map, which
    // holds the radio's real-time threads up while it is made (base/shell.cpp)
    // - and the renderer is restarted at run time, in flight, when it stalls.
    // The renderer needs no parent-death signal: it ends at the IPC socket's
    // EOF, which the kernel delivers however this process goes.
    void start() {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair)) throw std::runtime_error("Cannot create HUD IPC pair");
        // The child's end becomes its fd 3. A dup2 onto the same number would
        // keep its close-on-exec flag, so it is moved off 3 first.
        if (pair[1] == 3) {
            const int moved = fcntl(pair[1], F_DUPFD_CLOEXEC, 4);
            close(pair[1]);
            if (moved < 0) { close(pair[0]); throw std::runtime_error("Cannot prepare HUD IPC"); }
            pair[1] = moved;
        }
        const std::string w = std::to_string(width), h = std::to_string(height), sc = std::to_string(scale);
        const std::string in = std::to_string(place.inset), lift = std::to_string(place.height);
        const char* argv[] = {executable.c_str(), "--ipc-fd", "3", "--width", w.c_str(), "--height", h.c_str(),
                              "--assets", assets.c_str(), "--scale", sc.c_str(), "--arena", arena ? "1" : "0",
                              "--inset", in.c_str(), "--lift", lift.c_str(), nullptr};
        posix_spawn_file_actions_t fa;
        posix_spawnattr_t at;
        posix_spawn_file_actions_init(&fa);
        posix_spawnattr_init(&at);
        sigset_t none, defaults;
        sigemptyset(&none);
        sigemptyset(&defaults);
        for (int s : {SIGPIPE, SIGTERM, SIGINT, SIGUSR1}) sigaddset(&defaults, s);
        int rc = posix_spawn_file_actions_adddup2(&fa, pair[1], 3);
        if (!rc) rc = posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        if (!rc) rc = posix_spawnattr_setsigmask(&at, &none);
        if (!rc) rc = posix_spawnattr_setsigdefault(&at, &defaults);
        if (!rc) rc = posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        pid_t pid = -1;
        if (!rc) rc = posix_spawn(&pid, executable.c_str(), &fa, &at, const_cast<char* const*>(argv), ::environ);
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        close(pair[1]);
        if (rc) { close(pair[0]); throw std::runtime_error(std::string("Cannot start kestrel-hud: ") + std::strerror(rc)); }
        child = pid; socket = pair[0]; progress_at = monotonic_us();
        std::printf("HUD_PROCESS pid=%d executable=%s restarts=%llu\n", int(child), executable.c_str(), (unsigned long long)restarts);
    }
    void packet(hud_ipc::Packet& p, uint64_t now) {
        using namespace hud_ipc;
        if (p.fd >= 0) throw std::runtime_error("Unexpected fd from HUD renderer");
        if (p.type == Type::Hello) {
            if (buffer || p.sequence != 0) throw std::runtime_error("Duplicate HUD setup");
            auto next = decode_layout(p.payload);
            if (next.width != uint32_t(width) || next.height != uint32_t(height)) throw std::runtime_error("HUD viewport mismatch");
            buffer = std::make_unique<HudBuffer>(next); layout = next; ++revision;
        } else if (p.type == Type::Frame && setup) {
            const auto f = decode_frame(p.payload);
            if (!p.sequence || p.sequence > sent || p.sequence <= accepted || int(f.slot) == front)
                throw std::runtime_error("Invalid HUD frame sequence/lease");
            if (f.changed_regions >> layout.regions.size()) throw std::runtime_error("Invalid HUD damage mask");
            // update() runs only between completed synchronous UI refreshes.
            // The old front buffer cannot be released while draw tasks use it.
            drop_images(images);
            if (front >= 0) releases.emplace_back(uint32_t(front), accepted);
            front = int(f.slot); accepted = p.sequence; stats = f;
            ++trace_drawn; trace_render += f.render_us; trace_render_max = std::max<uint64_t>(trace_render_max, f.render_us);
            if (f.changed_regions) ++trace_changed;
            images_for(images, *buffer, f.slot); ++revision; ++frames;
            changed |= f.changed_regions;
            for (size_t i = 0; i < damage.size(); ++i) damage[i] = hud_ipc::unite(damage[i], f.damage[i]);
        } else throw std::runtime_error("Unexpected HUD renderer message");
        progress_at = now;
    }
};
void HudClient::Impl::trace(const HudData& data, uint64_t now) {
    if (!data.panels[0].debug) { trace_at = 0; trace_last.reset(); trace_why.clear(); return; }
    if (trace_at && now - trace_at < 1000000) return;
    const uint64_t gnd = proc_ticks(getpid()), hud = child > 0 ? proc_ticks(child) : 0;
    const auto [busy, all] = system_ticks();
    if (trace_at) {
        const double s = (now - trace_at) / 1e6, hz = double(sysconf(_SC_CLK_TCK));
        auto pct = [&](uint64_t a, uint64_t b) { return a >= b ? (a - b) / hz / s * 100.0 : 0.0; };
        std::vector<std::pair<uint32_t, std::string>> v;
        for (const auto& kv : trace_why) v.push_back({kv.second, kv.first});
        std::sort(v.rbegin(), v.rend());
        std::string why;
        for (size_t k = 0; k < v.size() && k < 6; ++k) why += (k ? ", " : " ") + v[k].second + " " + std::to_string(v[k].first);
        std::printf("hud: %.1f s: %llu sent, %llu drawn, %llu changed pixels | draw avg %.1f ms max %.1f ms | "
                    "cpu kestrel-gnd %.0f%% kestrel-hud %.0f%% system %.0f%% | why:%s\n",
                    s, (unsigned long long)trace_sent, (unsigned long long)trace_drawn, (unsigned long long)trace_changed,
                    trace_drawn ? trace_render / 1000.0 / trace_drawn : 0.0, trace_render_max / 1000.0,
                    pct(gnd, trace_gnd), hud && trace_hud && child == trace_child ? pct(hud, trace_hud) : 0.0,
                    all > trace_all ? 100.0 * (busy - trace_busy) / (all - trace_all) : 0.0, why.empty() ? " -" : why.c_str());
    }
    trace_at = now; trace_gnd = gnd; trace_hud = hud; trace_child = child; trace_busy = busy; trace_all = all;
    trace_sent = trace_drawn = trace_changed = trace_render = trace_render_max = 0; trace_why.clear();
}
HudClient::HudClient(int w, int h, const std::string& assets, const std::string& executable, int scale, bool arena,
                     hud_place::Placement place)
    : impl_(std::make_unique<Impl>(w, h, assets, executable, scale, arena, place)) {}
HudClient::~HudClient() = default;
void HudClient::update(const HudData& data, uint64_t now) {
    auto& s = *impl_;
    s.changed = 0; s.damage = {};
    s.reap(now);
    // UI Scaling: the renderer's layout and ground are made for one scale,
    // for the canopy or ARENA, and for one place on the screen. A new one waits until the setting rests
    // for 300 ms, then replaces it.
    const bool arena = data.arena_style != 0;
    if (const int wanted = Impl::setup_of(data.text_scale, arena, data.placement);
        wanted != Impl::setup_of(s.scale, s.arena, s.place)) {
        if (wanted != s.wanted_setup) { s.wanted_setup = wanted; s.wanted_since = now; }
        if (s.socket < 0 || now - s.wanted_since >= 300000) {
            if (s.socket >= 0) s.stop();
            s.scale = data.text_scale; s.arena = arena; s.place = data.placement; s.retry_at = 0;
        }
    } else s.wanted_setup = 0;
    if (s.socket < 0) {
        if (now < s.retry_at) return;
        // One renderer at a time while memory is short: the next starts once
        // the last has gone, or after 3 s if it will not go.
        if (!s.dying.empty() && now - s.dying.front().since < 3000000) return;
        try { s.start(); } catch (const std::exception& e) { std::fprintf(stderr, "HUD restart: %s\n", e.what()); s.retry_at = now + 500000; return; }
    }
    try {
        for (int i = 0; i < 8; ++i) { hud_ipc::Packet p; if (!hud_ipc::receive(s.socket, p)) break; s.packet(p, now); }
        if (s.buffer && !s.setup) {
            if (!hud_ipc::send(s.socket, hud_ipc::Type::Setup, 0, hud_ipc::encode(s.layout), s.buffer->fd())) return;
            s.setup = true;
        }
        for (size_t i = 0; i < s.releases.size();) {
            const auto [slot, seq] = s.releases[i]; hud_ipc::Frame f; f.slot = slot;
            if (!hud_ipc::send(s.socket, hud_ipc::Type::Release, seq, hud_ipc::encode(f))) break;
            s.releases.erase(s.releases.begin() + i);
        }
        if (s.setup) {
            const HudData* sent_data = &data;
            if (!s.metrics) {
                s.without_metrics = data; s.without_metrics.metrics.clear();
                sent_data = &s.without_metrics;
            }
            auto wire = hud_ipc::encode(*sent_data);
            if (wire != s.last_sent) {
                const uint64_t seq = s.sequence + 1;
                if (hud_ipc::send(s.socket, hud_ipc::Type::Data, seq, wire)) {
                    if (s.sent == s.accepted) s.progress_at = now;
                    s.sequence = s.sent = seq; s.last_sent = std::move(wire);
                    if (data.panels[0].debug) {
                        ++s.trace_sent;
                        if (s.trace_last) hud_changes(*s.trace_last, *sent_data, s.trace_why);
                        s.trace_last = *sent_data;
                    }
                }
            }
        }
        s.trace(data, now);
        if ((!s.setup || s.sent > s.accepted) && now >= s.progress_at && now - s.progress_at > 2000000)
            throw std::runtime_error("HUD renderer stalled");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "HUD disconnected: %s; renderer will restart\n", e.what());
        s.stop(); ++s.restarts; s.retry_at = now + 500000;
    }
}
const hud_ipc::Layout& HudClient::layout() const { return impl_->layout; }
const lv_image_dsc_t* HudClient::image(size_t i) const { return i < impl_->images.size() ? &impl_->images[i] : nullptr; }
uint64_t HudClient::revision() const { return impl_->revision; }
uint32_t HudClient::changed_regions() const { return impl_->changed; }
hud_ipc::Rect HudClient::damage(size_t i) const { return i < impl_->damage.size() ? impl_->damage[i] : hud_ipc::Rect{}; }
size_t HudClient::cache_bytes() const { return impl_->stats.cache_bytes; }
uint64_t HudClient::rasters() const { return impl_->stats.rasters; }
int HudClient::pid() const { return int(impl_->child); }
uint64_t HudClient::restarts() const { return impl_->restarts; }
int HudClient::scale() const { return impl_->scale; }
bool HudClient::arena() const { return impl_->arena; }
uint64_t HudClient::frames() const { return impl_->frames; }
uint64_t HudClient::render_us() const { return impl_->stats.render_us; }
} // namespace kestrel_ui
