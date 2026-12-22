#include "ui/controller.hpp"
#include "hud_source.hpp"
#include "hud_buffer.hpp"
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <cstdio>
#include <sys/socket.h>
#include <unistd.h>

namespace {
void check(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
template<class F> void rejects(F f, const char* text) {
    bool caught = false; try { f(); } catch (const std::exception&) { caught = true; } check(caught, text);
}
}
int main(int argc, char** argv) {
    using namespace kestrel_ui;
    using namespace kestrel_ui::hud_ipc;
    try {
        if (argc != 3 && argc != 4) throw std::runtime_error("Usage: hud-tests ASSETS HUD_EXECUTABLE [vector]");
        const bool vector = argc == 4 && std::string(argv[3]) == "vector";
        HudData data; data.status = "NO RF LINK"; 
        data.panels[1].content = canopy::content(canopy::default_layout(), canopy::Readings{})[1];
        data.panels[1].content.tracks[0].label = "RC RSSI"; data.panels[1].content.tracks[0].level = 0.45f;
        {
            canopy::RowPart temp; temp.text = " • 88C"; temp.alert = 2;
            data.panels[1].content.rows[0].parts.push_back(temp);
        }
        data.panels[1].content.tracks[1].link_alert = 1;
        const auto wire = encode(data);
        check(encode(decode_data(wire)) == wire, "HUD schema round trip");
        // (The spots' content is last; ARENA's style before it, the alerts before that.)
        const size_t arena_at = wire.size() - spots_bytes(data) - 1;
        auto bad_alert = wire; bad_alert[arena_at - 1] = 3;
        rejects([&] { decode_data(bad_alert); }, "Unknown alert rejected");
        auto short_wire = wire; short_wire.resize(short_wire.size() - 2); rejects([&] { decode_data(short_wire); }, "Truncated fields rejected");
        auto old_wire = wire; old_wire.resize(arena_at);
        check(decode_data(old_wire).arena_style == 0, "A HUD recorded before ARENA decodes, without it");
        {
            // A recording from before the spots: its fixed fields, drawn as they were.
            auto legacy = wire; legacy.resize(arena_at + 1);
            const auto back = decode_data(legacy);
            check(back.panels[0].content.figures[0].shown && back.panels[0].content.figures[0].value == "--" &&
                  !back.panels[0].content.figures[0].known, "A HUD recorded before the spots decodes, its headline unknown");
            auto bad_spot = wire; bad_spot[arena_at + 1] = 9;
            rejects([&] { decode_data(bad_spot); }, "Unknown spots format rejected");
        }
        {
            // Every spot's content survives the wire.
            HudData d;
            canopy::Readings r; r.fc_fresh = true; r.have_cell_v = true; r.cell_v = 3.71f; r.have_amps = true; r.amps = 12.5f;
            r.dist_m = 1234; r.have_mode = true; r.mode = "ACRO"; r.vtx_head = "VTX 5800MHz • "; r.vtx_temp = "61C";
            r.rate_line = "4.0Mbps • 20ms • 1080p60"; r.range_norm = 0.5f; r.link_warn = 1;
            const auto spots = canopy::content(canopy::default_layout(), r);
            d.panels[0].content = spots[0]; d.panels[1].content = spots[1];
            const auto back = decode_data(encode(d));
            check(back.panels[0].content == spots[0] && back.panels[1].content == spots[1], "The spots' content round trip");
        }
        {
            HudData a = data; a.arena_style = 2;
            a.arena_panels[0].bars.push_back({0, 0.04f, {{0.5f, {0, 0.9f, 1}}, {0.25f, {1, 1, 0}}}});
            a.arena_panels[1].rows.push_back({0.075f, 0.07f, {"LINK 80%", {0, 0.9f, 1}}, {"STANDBY | ", {1, 0.75f, 0.2f}}});
            a.arena_panels[0].rows.push_back({0.245f, 0.07f, {"   REC  1:15", {1, 0.35f, 0.35f}}, {}});
            const auto arena_wire = encode(a);
            const auto back = decode_data(arena_wire);
            check(encode(back) == arena_wire && back.arena_style == 2 && back.arena_panels[1].rows[0].lead.text == "STANDBY | " &&
                  back.arena_panels[0].bars[0].parts[1].value == 0.25f, "ARENA round trip");
            a.arena_panels[0].bars[0].parts[0].value = 1.5f; rejects([&] { encode(a); }, "ARENA bar past its end rejected (whole segments only)");
            a.arena_style = 3; rejects([&] { encode(a); }, "Unknown ARENA style rejected");
        }
        {
            // Damage: the bounds of the pixels that changed, nothing when none did.
            std::vector<uint8_t> x(40 * 30 * 4, 0), y = x;
            check(changed_area(x.data(), y.data(), 40, 30).empty(), "No change, no damage");
            y[(5 * 40 + 7) * 4 + 3] = 255; y[(12 * 40 + 30) * 4] = 1;
            check(changed_area(x.data(), y.data(), 40, 30) == Rect{7, 5, 24, 8}, "Damage bounds every changed pixel");
            check(unite(Rect{7, 5, 24, 8}, Rect{0, 0, 2, 2}) == Rect{0, 0, 31, 13} && unite(Rect{}, Rect{1, 1, 1, 1}) == Rect{1, 1, 1, 1},
                  "Damage unites");
            Frame f; f.slot = 1; f.changed_regions = 1; f.damage[0] = {7, 5, 24, 8};
            check(decode_frame(encode(f)).damage[0] == f.damage[0], "Damage round trip");
        }
        {
            // The hollow REC dot, in a text an older reader leaves alone.
            HudData d = data; d.panels[0].recording = d.panels[0].rec_direct = true;
            const auto direct = encode(d);
            const auto back = decode_data(direct);
            check(back.panels[0].rec_direct && !back.panels[1].rec_direct && encode(back) == direct && !decode_data(wire).panels[0].rec_direct, "REC's hollow dot round trip");
            check(direct.size() > wire.size() && std::equal(wire.end() - spots_bytes(data), wire.end(), direct.end() - spots_bytes(data)),
                  "No field added at the end: an older build still reads it");
        }
        auto extra_wire = wire; extra_wire.push_back(0); rejects([&] { decode_data(extra_wire); }, "Trailing fields rejected");
        auto bad_flag = wire; bad_flag[0] = 2; rejects([&] { decode_data(bad_flag); }, "Non-boolean flags rejected");
        data.panels[0].content.figures[0].value.assign(129, 'x'); rejects([&] { encode(data); }, "Long strings rejected");
        data.panels[0].content.figures[0].value = "--"; data.panels[0].dim = std::numeric_limits<float>::quiet_NaN();
        rejects([&] { encode(data); }, "NaN presentation values rejected");
        HudData metrics;
        metrics.metrics.push_back({HudMetricId::Rc, true, true, .45f, "RC RSSI", "45", "%", {"0", "25", "50", "75", "100"}});
        check(encode(decode_data(encode(metrics))) == encode(metrics), "Display-ready metric round trip");
        metrics.metrics.push_back(metrics.metrics.front());
        rejects([&] { encode(metrics); }, "Duplicate metric IDs rejected");
        Layout layout{1920, 1080, {{0, 720, 960, 360, Role::LeftWing}}};
        check(decode_layout(encode(layout)) == layout, "Surface layout round trip");
        auto bad_layout = layout; bad_layout.regions[0].width = 2000;
        rejects([&] { bad_layout.validate(); }, "Out-of-viewport regions rejected");
        bad_layout = layout; bad_layout.regions.assign(9, layout.regions[0]);
        rejects([&] { bad_layout.validate(); }, "Excessive region counts rejected");
        int sockets[2]; check(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, sockets), "Socket pair");
        {
            HudBuffer buffer(layout);
            check(send(sockets[0], Type::Setup, 0, encode(layout), buffer.fd()), "Descriptor transfer");
            Packet packet; check(receive(sockets[1], packet) && packet.type == Type::Setup && packet.fd >= 0, "Setup received");
            check(fcntl(packet.fd, F_GETFD) & FD_CLOEXEC, "Received descriptor is close-on-exec");
            const int fd = packet.fd; packet.fd = -1;
            HudBuffer peer(decode_layout(packet.payload), fd);
            buffer.region(1, 0)[17] = 123;
            check(peer.region(1, 0)[17] == 123, "Shared pixels are shared, not socket-copied");
            rejects([&] { peer.region(2, 0); }, "Invalid buffer slot rejected");
        }
        const uint8_t bad_header[16]{};
        check(::send(sockets[0], bad_header, sizeof(bad_header), 0) == sizeof(bad_header), "Malformed test packet sent");
        rejects([&] { Packet packet; receive(sockets[1], packet); }, "Unknown protocol header rejected");
        close(sockets[0]); close(sockets[1]);

        lv_init();
        {
            auto* display = lv_display_create(1920, 1080); lv_display_set_color_format(display, LV_COLOR_FORMAT_ARGB8888);
            {
                Model model; Controller controller(model);
                // Every frame here at one instant: the canopy's 4 Hz hold
                // (canopy::FigureHold) would keep the RSSI changes back, and
                // the worker would be sent nothing new. The hold's own tests:
                // ui/preferences_tests.cpp, tools/test/flight_replay_test.cpp.
                controller.set_figure_hold_us(0);
                uint64_t now = monotonic_us();
                model.backend.vrx.stamp_us = now; model.backend.vrx.connected = true; model.backend.vrx.mcs = 10;
                model.assume_live_video(now);
                model.backend.vrx.voltage_mv = 11512; model.backend.vrx.cpu_temperature_x100 = 5800;
                auto& f = model.backend.flight; f.stamp_us = now; f.have_pack_v = true; f.pack_v = 11.8f;
                f.have_amps = true; f.amps = 0.1f; f.have_rssi = true; f.rssi_pct = 45; f.arm = 0;
                model.visual.visible = true; model.visual.rule = model.visual.shade = model.visual.block = 1;
                InlineHud reference(1920, 1080, argv[1], vector ? HudStyle::Vector : HudStyle::Canopy); HudClient worker(1920, 1080, argv[1], argv[2]);
                uint64_t failures = 0;   // renderers killed so far
                auto compare = [&](const HudData& given) {
                    reference.update(given, monotonic_us());
                    std::unique_ptr<InlineHud> cold;
                    if (vector) {
                        cold = std::make_unique<InlineHud>(1920, 1080, argv[1], HudStyle::Vector);
                        cold->update(given, monotonic_us());
                    }
                    const auto before = worker.frames(); const uint64_t deadline = monotonic_us() + 4000000;
                    do {
                        worker.update(given, monotonic_us());
                        if (worker.frames() > before) break;
                        usleep(2000);
                    } while (monotonic_us() < deadline);
                    check(worker.frames() > before, "Worker returned a frame");
                    check(worker.layout() == reference.layout(), "Worker surface bounds match reference");
                    for (size_t i = 0; i < reference.layout().regions.size(); ++i) {
                        const auto* a = reference.image(i); const auto* b = worker.image(i);
                        check(a && b && a->data_size == b->data_size && !std::memcmp(a->data, b->data, a->data_size),
                              "Shared worker frame differs from synchronous renderer");
                        if (cold) check(!std::memcmp(a->data, cold->image(i)->data, a->data_size),
                                        "Cached Vector regions differ from a fresh render");
                    }
                    check(worker.restarts() == failures, "Normal frames require no renderer restart");
                };
                compare(controller.hud_data(now));
                f.rssi_pct = 0; compare(controller.hud_data(now));
                const uint32_t rc_damage = vector ? (1u << 2) | (1u << 4) : 1u << 1;
                check(worker.changed_regions() == rc_damage && reference.changed_regions() == rc_damage,
                      "RSSI updates damage only RC instrument regions");
                controller.set_scene(SceneMode::GalleryBrowse); compare(controller.hud_data(now));
                for (size_t i = 0; i < worker.layout().regions.size(); ++i) {
                    const auto* image = worker.image(i);
                    for (size_t j = 0; j < image->data_size; ++j) check(image->data[j] == 0, "Gallery HUD surfaces are transparent");
                }
                const auto hidden_frames = worker.frames();
                controller.set_scene(SceneMode::GalleryPlayback); f.pack_v = 11.5f;
                for (int i = 0; i < 8; ++i) { worker.update(controller.hud_data(now), monotonic_us()); usleep(2000); }
                check(worker.frames() == hidden_frames, "Hidden telemetry changes do not trigger HUD drawing");
                controller.set_scene(SceneMode::Live); f.rssi_pct = 80; compare(controller.hud_data(now));
                // Kill only the passive renderer. State and graphics host survive.
                const int old_pid = worker.pid(); kill(old_pid, SIGKILL);
                const uint64_t deadline = monotonic_us() + 5000000;
                const auto before = worker.frames();
                do { worker.update(controller.hud_data(now), monotonic_us()); usleep(2000); }
                while ((worker.pid() == old_pid || worker.frames() == before) && monotonic_us() < deadline);
                check(worker.pid() > 0 && worker.pid() != old_pid && worker.frames() > before && worker.restarts() == 1,
                      "Killed HUD restarts and receives current data");
                check(!model.menu_open && f.rssi_pct == 80, "Renderer restart cannot change UI/telemetry state");
                failures = 1;
                if (!vector) {
                    // HUD Style ARENA FULL: a renderer of its own, laid out for it,
                    // its pixels those drawn inline; only what changed drawn again.
                    auto prefs = model.preferences(); prefs.hud = 3; model.set_preferences(prefs);
                    model.backend.video = {now, 1920, 1080, 60, 31.5f};
                    // ARENA shows the radio's readings as the controller kept
                    // them on its last tick with a link (the app ticks every loop).
                    controller.tick(now);
                    const uint64_t baking = monotonic_us();
                    reference.update(controller.hud_data(now), monotonic_us());
                    std::printf("ARENA renderer made (inline) in %llu ms\n", (unsigned long long)(monotonic_us() - baking) / 1000);
                    for (const uint64_t t0 = monotonic_us(); monotonic_us() - t0 < 8000000;) {
                        const auto seen = worker.frames();
                        worker.update(controller.hud_data(now), monotonic_us());
                        if (worker.frames() > seen && worker.layout() == reference.layout()) break;
                        usleep(5000);
                    }
                    check(worker.arena() && worker.restarts() == 1 && worker.layout() == reference.layout(),
                          "ARENA starts a renderer laid out for it");
                    f.rssi_pct = 60; compare(controller.hud_data(now));
                    check(worker.changed_regions() == 0 && reference.changed_regions() == 0, "A reading ARENA does not show draws nothing");
                    model.backend.vrx.mcs = 5; controller.tick(now); compare(controller.hud_data(now));
                    const auto d = worker.damage(1);
                    check(worker.changed_regions() == 1u << 1 && reference.changed_regions() == 1u << 1 && d == reference.damage(1) &&
                          !d.empty() && d.height < worker.layout().regions[1].height / 2,
                          "A new MCS draws part of the right panel again, nothing else");
                }
            }
            lv_display_delete(display);
        }
        lv_deinit();
        std::puts("PASS: strict schema, fd/shared buffers, exact worker pixels, gallery pause and crash/resync");
        return 0;
    } catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
}
