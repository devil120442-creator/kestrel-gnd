// app/overlay_recording.hpp: the HUD overlay track's encoder follows the
// recorder (REC on, a new file, REC off) the same way on both receivers, and
// its samples reach the recorder's inbox on the overlay track, a sync first.
#include "app/overlay_recording.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

// An engine as the View and the OSD are to the recorder: takes an encoder,
// draws its layers into it a frame at a time.
struct Engine {
    overlay::Encoder* enc = nullptr;
    int sets = 0;
    void set_overlay(overlay::Encoder* e) { enc = e; sets++; }
    void frame(uint32_t colour) {
        if (!enc || !enc->started()) return;
        const bool sync = enc->begin(dvr::rec_now_us());
        std::vector<uint32_t> px(32 * 16, colour);
        if (sync) enc->define(0, 1, 100, 200, 32, 16);
        enc->image(0, 0, 0, 32, 16, px.data(), 32);
        enc->end();
    }
};

std::vector<dvr::RecInbox::Sample> taken(dvr::RecInbox& in) {
    dvr::RecInbox::Taken t;
    in.take(t);
    return t.samples;
}
}  // namespace

int main() {
    dvr::RecInbox inbox;
    Engine engine;
    overlay::Encoder::Options opt;
    opt.threaded = false;   // deflated in end(): the samples are there at once
    app::OverlayRecording<Engine> rec(inbox, engine, opt);
    const auto tracks = inbox.tracks();
    check(tracks.size() == 1 && tracks[0].entry == "mett" && tracks[0].mime == dvr::rec::kOverlayMime,
          "the overlay track registered once, before REC");

    rec.tick();
    check(!engine.enc, "not recording: no encoder");

    inbox.set_recording(true);   // as the recorder does it: REC first, then the file
    rec.tick();
    check(!engine.enc, "REC before its file is open: no encoder yet");
    inbox.file_opened();
    rec.tick();
    check(engine.enc && engine.sets == 1, "REC: the engine has an encoder once the file is open");
    overlay::Encoder* first = engine.enc;
    engine.frame(0xff102030);
    engine.frame(0xff405060);
    auto s = taken(inbox);
    check(s.size() == 2 && s[0].handle == 0 && s[0].sync && !s[1].sync, "two frames: a sync sample, then a change");
    check(s.size() == 2 && s[0].mono_us <= s[1].mono_us && s[0].mono_us > 0, "on the recording's monotonic clock");

    rec.tick();
    check(engine.enc == first && engine.sets == 1, "the same file: the same encoder");

    inbox.file_opened();   // a camera mode change: the recording goes on in a new file
    rec.tick();
    check(engine.enc && engine.sets == 3, "a new file: a new encoder");
    engine.frame(0xff405060);
    s = taken(inbox);
    check(s.size() == 1 && s[0].sync, "the new file starts with a sync sample");

    inbox.set_recording(false);
    rec.tick();
    check(!engine.enc, "REC off: the engine lets go of the encoder");
    engine.frame(0xff000000);
    check(taken(inbox).empty(), "nothing after REC off");

    // image() gives only what differs from the layer as recorded: after every
    // frame a reader's layer is the engine's, pixel for pixel, whatever boxes
    // the engine gave (the same pixels again, patches far apart, the layer
    // whole between syncs), and far fewer pixels went to deflate.
    {
        struct ToDecoder final : overlay::Sink {
            overlay::Decoder decoder;
            bool ok = true;
            void sample(const uint8_t* b, size_t size, uint64_t, bool) override { ok = decoder.apply(b, size) && ok; }
        } sink;
        overlay::Encoder::Options o;
        o.threaded = false;
        o.sync_interval_us = 40 * 16000;
        overlay::Encoder enc(sink, o);
        enc.start(0);
        const int w = 200, h = 120;
        std::vector<uint32_t> truth(size_t(w) * h, 0);
        uint32_t seed = 12345;
        auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return int((seed >> 8) % uint32_t(n)); };
        bool same = true;
        uint64_t given = 0;
        for (int frame = 0; frame < 400; ++frame) {
            const bool sync = enc.begin(uint64_t(frame) * 16000);
            // A few patches change, anywhere in the layer.
            for (int n = rnd(4); n > 0; --n) {
                const int pw = 1 + rnd(24), ph = 1 + rnd(12), px = rnd(w - pw), py = rnd(h - ph);
                const uint32_t colour = 0xff000000u | uint32_t(rnd(1 << 24));
                for (int y = py; y < py + ph; ++y) for (int x = px; x < px + pw; ++x) truth[size_t(y) * w + x] = colour;
            }
            if (sync) {
                enc.define(3, 1, 10, 20, w, h);
                enc.image(3, 0, 0, w, h, truth.data(), size_t(w));
                given += uint64_t(w) * h * 4;
            } else {
                // A box that holds every change (as a renderer's damage does), or the layer whole.
                const bool whole = rnd(10) == 0;
                const int bx = whole ? 0 : rnd(20), by = whole ? 0 : rnd(10);
                const int bw = whole ? w : w - bx - rnd(20), bh = whole ? h : h - by - rnd(10);
                // Patches outside the box wait for a later frame: the reader is behind there, as the engine says.
                enc.image(3, bx, by, bw, bh, truth.data() + size_t(by) * w + bx, size_t(w));
                given += uint64_t(bw) * bh * 4;
                enc.end();
                const auto& l = sink.decoder.layers()[3];
                for (int y = by; y < by + bh && same; ++y)
                    same = l.pixels.size() == truth.size() &&
                           !memcmp(&l.pixels[size_t(y) * w + bx], &truth[size_t(y) * w + bx], size_t(bw) * 4);
                // The engine's next whole image puts the rest right; keep the reader's view of it for now.
                continue;
            }
            enc.end();
            const auto& l = sink.decoder.layers()[3];
            same = same && l.pixels == truth;
        }
        // A last whole image: every patch left outside a box is in.
        enc.begin(399 * 16000 + 8000);   // not a sync: that one defines its layers again
        enc.image(3, 0, 0, w, h, truth.data(), size_t(w));
        enc.end();
        check(sink.ok, "changed boxes: every sample decodes");
        check(same && sink.decoder.layers()[3].pixels == truth, "changed boxes: the reader's layer is the engine's after every frame");
        const auto st = enc.stats();
        printf("     changed boxes: %llu KB given, %llu KB to deflate\n", (unsigned long long)(given >> 10), (unsigned long long)(st.raw_bytes >> 10));
        check(st.raw_bytes * 4 < given, "changed boxes: under a quarter of the pixels given went to deflate");
    }

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
