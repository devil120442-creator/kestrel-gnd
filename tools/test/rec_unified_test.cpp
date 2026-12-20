#include <algorithm>
// The unified recording (dvr/rec_tracks.hpp, dvr/camera_track.hpp, the
// muxer's metadata tracks, dvr/dvr_recover.cpp): one MP4 with the video, the
// GPMF gyro track and the JSON metadata track.
//
//   rec_unified_test                       the checks (ctest)
//   rec_unified_test keep <dir>            the same, its files left in <dir>
//                                          (tools/test/rec_unified_check.py
//                                          runs ffprobe/ffmpeg on them)
//   rec_unified_test remux in.mp4 [in.mp4.telemetry.jsonl] out.mp4 [cut.mp4] [--overlay DIR]
//       a recording as the receivers wrote it before (HEVC + IMU SEI +
//       sidecar) through the receivers' own writer, CameraTrack, as if it
//       came off the radio now: what a receiver records from the same stream
//       (compared with docs-notes/ref/kestrel_remux.py by
//       tools/test/rec_unified_check.py). cut.mp4: also the same recording
//       cut off two thirds in, as a power cut leaves it, then recovered.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "dvr/camera_track.hpp"
#include "dvr/dvr_recover.hpp"
#include "dvr/rec_tracks.hpp"
#include "dvr/writer.hpp"
#include "recording_fixture.hpp"
#include "system/recorded_telemetry.hpp"
#include "third_party/minimp4.h"
#include "third_party/nlohmann/json.hpp"

const uint8_t* kestrel_uuid_bytes();

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

using Bytes = std::vector<uint8_t>;

Bytes read_file(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ---- a synthetic kestrel-air-IMU1 SEI ---------------------------------------------------

void le(Bytes& o, uint64_t v, int n) { for (int i = 0; i < n; i++) o.push_back((uint8_t)(v >> (8 * i))); }

Bytes imu_sei(uint64_t pts, uint64_t t0, int n, int seed) {
    Bytes p(kestrel_uuid_bytes(), kestrel_uuid_bytes() + 16);
    p.push_back(1);                 // version
    p.push_back(0);                 // flags
    le(p, seed & 0xffff, 2);        // picture
    le(p, pts, 8);
    le(p, t0, 8);
    le(p, n, 2);
    le(p, 164, 2);                  // 16.4 LSB per deg/s
    le(p, 2048, 2);                 // LSB per g
    for (int k = 0; k < n; k++) {
        le(p, k * 1000, 2);
        const int x = seed * 31 + k;
        // zeros on purpose, for the emulation prevention
        for (int a = 0; a < 3; a++) le(p, (uint16_t)(int16_t)((x * (a + 1)) % 2000 - 1000), 2);
        le(p, 0, 2); le(p, 0, 2); le(p, 2048, 2);
    }
    Bytes rb{5};
    size_t ps = p.size();
    while (ps >= 255) { rb.push_back(255); ps -= 255; }
    rb.push_back((uint8_t)ps);
    rb.insert(rb.end(), p.begin(), p.end());
    rb.push_back(0x80);
    Bytes nal{0, 0, 0, 1, 40 << 1, 1};
    int zeros = 0;
    for (uint8_t c : rb) {
        if (zeros >= 2 && c <= 3) { nal.push_back(3); zeros = 0; }
        nal.push_back(c);
        zeros = c == 0 ? zeros + 1 : 0;
    }
    return nal;
}

// An access unit: the fixture's picture k % 8 (0 is the IDR), another suffix
// SEI that is not ours, and the IMU's.
Bytes picture(size_t k, bool imu) {
    Bytes au = recording_frames[k % recording_frames.size()];
    const Bytes other{0, 0, 0, 1, 40 << 1, 1, 5, 2, 'h', 'i', 0x80};
    au.insert(au.end(), other.begin(), other.end());
    if (imu) {
        // 1 kHz, 16 or 17 samples a picture at 60 fps; air clock 5 s ahead
        const uint64_t pts = 5000000 + k * 16667;
        const Bytes s = imu_sei(pts, pts - 16667, 16 + (k % 3 == 0), (int)k);
        au.insert(au.end(), s.begin(), s.end());
    }
    return au;
}

// ---- reading the result -----------------------------------------------------------------

struct Mp4 {
    Bytes f;
    MP4D_demux_t m{};
    bool ok = false;
    explicit Mp4(const std::string& path) : f(read_file(path)) {
        ok = !f.empty() && MP4D_open(&m, [](int64_t off, void* buf, size_t n, void* ctx) -> int {
            Bytes& b = *static_cast<Bytes*>(ctx);
            if (off < 0 || (size_t)off + n > b.size()) return 1;
            memcpy(buf, b.data() + off, n);
            return 0;
        }, &f, (int64_t)f.size());
    }
    ~Mp4() { if (ok) MP4D_close(&m); }
    Bytes sample(unsigned t, unsigned i, unsigned* ts = nullptr, unsigned* dur = nullptr) const {
        unsigned bytes = 0, t0 = 0, d = 0;
        const auto off = MP4D_frame_offset(&m, t, i, &bytes, &t0, &d);
        if (ts) *ts = t0;
        if (dur) *dur = d;
        if (off + bytes > f.size()) return {};
        return Bytes(f.begin() + off, f.begin() + off + bytes);
    }
};

// The boxes of the file: a path of names to the first match's body.
bool find_box(const Bytes& f, size_t s, size_t e, const std::vector<std::string>& path, size_t depth, size_t& at,
              size_t& n) {
    for (size_t i = s; i + 8 <= e;) {
        uint64_t size = ((uint32_t)f[i] << 24) | (f[i + 1] << 16) | (f[i + 2] << 8) | f[i + 3];
        size_t hdr = 8;
        if (size == 1) { size = 0; for (int k = 0; k < 8; k++) size = size << 8 | f[i + 8 + k]; hdr = 16; }
        if (size < hdr || i + size > e) return false;
        if (std::string((const char*)&f[i + 4], 4) == path[depth]) {
            if (depth + 1 == path.size()) { at = i + hdr; n = size - hdr; return true; }
            if (find_box(f, i + hdr, i + size, path, depth + 1, at, n)) return true;
        }
        i += size;
    }
    return false;
}

// The handler and sample entry of each track: "vide/hvc1", "meta/gpmd", "meta/mett:<mime>".
std::vector<std::string> track_kinds(const Bytes& f) {
    std::vector<std::string> out;
    size_t mo = 0, mn = 0;
    if (!find_box(f, 0, f.size(), {"moov"}, 0, mo, mn)) return out;
    for (size_t i = mo; i + 8 <= mo + mn;) {
        const uint32_t size = ((uint32_t)f[i] << 24) | (f[i + 1] << 16) | (f[i + 2] << 8) | f[i + 3];
        if (size < 8) break;
        if (!memcmp(&f[i + 4], "trak", 4)) {
            size_t h = 0, hn = 0, sd = 0, sn = 0;
            std::string k = "?";
            if (find_box(f, i + 8, i + size, {"mdia", "hdlr"}, 0, h, hn)) k = std::string((const char*)&f[h + 8], 4);
            if (find_box(f, i + 8, i + size, {"mdia", "minf", "stbl", "stsd"}, 0, sd, sn) && sn >= 16) {
                k += "/" + std::string((const char*)&f[sd + 12], 4);
                if (k == "meta/mett") k += ":" + std::string((const char*)&f[sd + 8 + 8 + 8 + 1]);
            }
            out.push_back(k);
        }
        i += size;
    }
    return out;
}

// GPMF: the GYRO rows and TSMP of one sample.
struct Gpmf { uint64_t stmp = 0; uint32_t tsmp = 0; std::vector<std::array<int16_t, 3>> gyro, accel; bool ok = false; };
Gpmf parse_gpmf(const Bytes& b) {
    Gpmf g;
    std::function<void(size_t, size_t, int)> walk = [&](size_t s, size_t e, int depth) {
        while (s + 8 <= e) {
            const std::string key((const char*)&b[s], 4);
            const uint8_t type = b[s + 4], size = b[s + 5];
            const size_t rep = (b[s + 6] << 8) | b[s + 7], n = size * rep, pad = (n + 3) & ~size_t(3);
            const size_t d = s + 8;
            if (d + pad > e) return;
            if (type == 0) walk(d, d + n, depth + 1);
            else if (key == "STMP" && g.gyro.empty()) { g.stmp = 0; for (int k = 0; k < 8; k++) g.stmp = g.stmp << 8 | b[d + k]; }
            else if (key == "TSMP" && g.gyro.empty()) g.tsmp = (b[d] << 24) | (b[d + 1] << 16) | (b[d + 2] << 8) | b[d + 3];
            else if (key == "GYRO" || key == "ACCL") {
                auto& rows = key == "GYRO" ? g.gyro : g.accel;
                for (size_t r = 0; r < rep; r++) {
                    std::array<int16_t, 3> v;
                    for (int a = 0; a < 3; a++) v[a] = (int16_t)((b[d + r * 6 + a * 2] << 8) | b[d + r * 6 + a * 2 + 1]);
                    rows.push_back(v);
                }
                if (key == "GYRO") g.ok = true;
            }
            s = d + pad;
        }
    };
    if (b.size() >= 8 && !memcmp(b.data(), "DEVC", 4)) walk(0, b.size(), 0);
    return g;
}

bool has_imu_sei(const Bytes& s) {
    for (size_t at = 0; at + 4 <= s.size();) {
        const size_t n = ((size_t)s[at] << 24) | (s[at + 1] << 16) | (s[at + 2] << 8) | s[at + 3];
        if (at + 4 + n > s.size()) return true;   // broken: count it as a failure
        const int t = (s[at + 4] >> 1) & 0x3f;
        if (t == 40 && memmem(&s[at + 4], n, dvr::rec::kImuUuid, 16)) return true;
        at += 4 + n;
    }
    return false;
}
int count_nals(const Bytes& s, int type) {
    int c = 0;
    for (size_t at = 0; at + 4 <= s.size();) {
        const size_t n = ((size_t)s[at] << 24) | (s[at + 1] << 16) | (s[at + 2] << 8) | s[at + 3];
        if (at + 4 + n > s.size()) break;
        c += ((s[at + 4] >> 1) & 0x3f) == type;
        at += 4 + n;
    }
    return c;
}

// ---- recording through CameraTrack -------------------------------------------------------

struct Recording {
    std::shared_ptr<dvr::RecInbox> inbox = std::make_shared<dvr::RecInbox>();
    dvr::CameraTrack track;
    int fd = -1;
    std::unique_ptr<DvrWriter> writer;
    Recording(bool hevc, int fps) : track(hevc, fps) {}
    bool open(const std::string& path, int w, int h, const std::vector<std::vector<uint8_t>>& ps, bool fragmented = true,
              bool screen = false) {
        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0) return false;
        writer = std::make_unique<DvrWriter>(fd);
        track.attach(inbox, screen);
        inbox->set_recording(true, !screen);   // as DvrRecorder does it
        track.params().replace(ps);
        if (!track.open(writer.get(), w, h, fragmented)) return false;
        return track.write_sets();
    }
    void close() {
        track.close();
        if (writer) writer->finish();
        writer.reset();
        if (fd >= 0) ::close(fd);
        fd = -1;
    }
};

std::string header_json(int angle) {
    nlohmann::json h = {{"build", "rec_unified_test"},
                        {"settings", "settings:\nkey: value\n"},
                        {"receiver", {{"board", "test"}}},
                        {"hud", {{"style", "canopy"}}},
                        {"air", {{"model", "test air"}, {"readout_us", 7400}, {"camera_angle", angle}}},
                        {"imu", {{"source", "camera"}, {"axes", "camera: x right, y down, z forward (OpenCV)"}}}};
    return h.dump();
}

// ---- the checks ---------------------------------------------------------------------------

void unit_checks() {
    // The SEI parser and the stripper.
    {
        const Bytes au = picture(1, true);
        Bytes out;
        std::vector<dvr::rec::ImuMsg> msgs;
        check(dvr::rec::strip_imu_sei(au.data(), au.size(), out, msgs), "an access unit's IMU SEI found");
        check(msgs.size() == 1 && msgs[0].s.size() == 16 && msgs[0].pts_us == 5016667 && msgs[0].gyro_lsb == 16.4,
              "its message read, through the emulation prevention");
        const Bytes plain = picture(1, false);
        check(out == plain, "the access unit without it is the rest, byte for byte (the other SEI kept)");
        Bytes o2;
        std::vector<dvr::rec::ImuMsg> m2;
        check(!dvr::rec::strip_imu_sei(plain.data(), plain.size(), o2, m2) && o2.empty(), "nothing to strip: untouched");
        // At the end (the receiver's own recordings): cut off in place.
        size_t n = au.size();
        std::vector<dvr::rec::ImuMsg> m3;
        check(dvr::rec::strip_trailing_imu_sei(au.data(), n, m3), "a trailing IMU SEI found");
        check(n == plain.size() && std::equal(plain.begin(), plain.end(), au.begin()),
              "cut to the picture before it, the other SEI kept");
        check(m3.size() == 1 && m3[0].pts_us == msgs[0].pts_us && m3[0].s.size() == msgs[0].s.size(),
              "the same message as the whole-picture search");
        size_t n2 = plain.size();
        std::vector<dvr::rec::ImuMsg> m4;
        check(!dvr::rec::strip_trailing_imu_sei(plain.data(), n2, m4) && n2 == plain.size() && m4.empty(),
              "no trailing IMU SEI: untouched");
        // Not last (a stream as it came, with something after it): left to strip_imu_sei.
        Bytes mid = au;
        const Bytes tail{0, 0, 0, 1, 40 << 1, 1, 5, 2, 'h', 'i', 0x80};
        mid.insert(mid.end(), tail.begin(), tail.end());
        size_t n3 = mid.size();
        std::vector<dvr::rec::ImuMsg> m5;
        check(!dvr::rec::strip_trailing_imu_sei(mid.data(), n3, m5) && n3 == mid.size(), "not last: untouched");
    }
    // The fit: arrival jitter removed, scale learned.
    {
        dvr::rec::GyroTrack g;
        for (int k = 0; k < 600; k++) {
            dvr::rec::ImuMsg m;
            m.pts_us = 1000000000ull + (uint64_t)(k * 16667 * 1.0001);
            m.t0_us = m.pts_us;
            m.gyro_lsb = 16.4;
            m.accel_lsb = 2048;
            m.s.push_back({0, {0, 0, 0}, {0, 0, 0}});
            const int jitter = (k * 7919) % 5 - 2;   // +-2 ms of arrival jitter
            g.add({m}, (uint64_t)(10000 + k * 1500 + jitter * 90));
        }
        printf("     scale %.6f\n", g.scale());
        check(std::fabs(g.scale() - 1 / 1.0001) < 2e-4, "the air clock's rate fitted through the jitter");
    }
    // The JSON: change-only, 10 a second at most, the msp array.
    {
        dvr::rec::MetaJson j;
        j.header_written();
        std::string out;
        uint64_t t = 0;
        j.readings(100, {{"flight.cell_v", 4.2}, {"imu.x", 1}}, {{"flight.mode", "ACRO"}});
        check(!j.take(100, out, t), "not before 100 ms after the header");
        check(!j.take(9000, out, t) && j.take(9001, out, t) && t == 9000 && out == "{\"flight.cell_v\":4.2,\"text\":{\"flight.mode\":\"ACRO\"}}",
              "the first readings, imu.* left out");
        j.readings(9100, {{"flight.cell_v", 4.2}, {"link.distance_m", 3}}, {{"flight.mode", "ACRO"}});
        const uint8_t pl[] = {1, 0, 0xff};
        j.msp(102000, 102, pl, 3);
        check(!j.take(18000, out, t) && j.take(18001, out, t) && t == 18000 &&
              out == "{\"link.distance_m\":3.0,\"msp\":[[102000,102,\"0100ff\"]]}", "only what changed, then the MSP");
        j.readings(30000, {{"flight.cell_v", 4.2}, {"link.distance_m", 3}}, {{"flight.mode", "ACRO"}});
        check(!j.take(99999, out, t), "nothing changed: no sample");
    }
}

// A recording through CameraTrack: `seconds` of the fixture at 60 fps with
// IMU SEI, readings and MSP; checked as minimp4 reads it back.
void recording_checks(const std::string& dir) {
    const std::string path = dir + "/unified.mp4";
    const int pictures = 3 * 60 + 7;
    {
        Recording r(true, 60);
        int refused = 0;
        r.inbox->set_header([] { return header_json(180); });
        check(r.open(path, 64, 64, recording_ps), "a recording opens with its data tracks");
        check(r.track.gyro_track() == 1 && r.track.meta_track() == 2, "tracks: video, GPMF, JSON");
        for (int k = 0; k < pictures; k++) {
            const uint64_t mono = 1000000000ull + k * 16667ull;
            auto s = std::make_shared<media::TelemetrySample>();
            s->values["flight.cell_v"] = 4.0 + (k / 30) * 0.01;   // changes every half second
            s->values["link.distance_m"] = 12;
            s->text["flight.mode"] = k < 100 ? "ANGLE" : "ACRO";
            r.inbox->put_readings(s, mono);
            if (k % 10 == 0) {
                const uint8_t raw[18] = {1, 2, 3};
                r.inbox->put_msp(102, raw, sizeof raw, mono);
            }
            const Bytes au = picture(k, true);
            refused += r.track.write_picture(au.data(), au.size(), 1500, mono) != MP4E_STATUS_OK;
        }
        r.close();
        check(!refused, "every picture taken");
    }
    Mp4 m(path);
    check(m.ok, "the file reads back (minimp4)");
    if (!m.ok) return;
    const auto kinds = track_kinds(m.f);
    check(kinds.size() == 3 && kinds[0] == "vide/hvc1" && kinds[1] == "meta/gpmd" &&
          kinds[2] == "meta/mett:application/vnd.fpvos.meta+json", "three tracks: hvc1, gpmd, mett + mime");
    check(m.m.track_count == 3 && m.m.track[0].sample_count == (unsigned)pictures, "every picture a sample");
    bool sei_gone = true, other_kept = true;
    for (unsigned i = 0; i < m.m.track[0].sample_count; i++) {
        const Bytes s = m.sample(0, i);
        sei_gone = sei_gone && !has_imu_sei(s);
        other_kept = other_kept && count_nals(s, 40) == 1;
    }
    check(sei_gone, "no picture keeps the IMU SEI");
    check(other_kept, "the other suffix SEI stays in each picture");
    // GPMF: one sample a second, 4 in all (3 s + 7 pictures), counted samples.
    check(m.m.track[1].sample_count == 4, "GPMF: one sample per second of video");
    uint32_t tsmp = 0;
    size_t rows = 0;
    bool stmp_ok = true, flipped = true;
    for (unsigned i = 0; i < m.m.track[1].sample_count; i++) {
        unsigned ts = 0, dur = 0;
        const Gpmf g = parse_gpmf(m.sample(1, i, &ts, &dur));
        check(g.ok && g.gyro.size() == g.accel.size(), "a GPMF sample with its GYRO and ACCL");
        rows += g.gyro.size();
        tsmp = g.tsmp;
        stmp_ok = stmp_ok && g.stmp >= (uint64_t)ts * 100 / 9 && g.stmp < (uint64_t)(ts + 90000) * 100 / 9;
        // Camera angle 180: accel z (chip +1 g) is -1 g in camera axes, and x/y turned twice.
        for (const auto& a : g.accel) flipped = flipped && a[2] == -1020 && a[0] == 0;
    }
    check(rows == tsmp && rows > 2800, "TSMP counts every sample written");
    check(stmp_ok, "STMP inside its sample's second");
    check(flipped, "the camera's axes: z forward = -chip z (-1 g = -9.81 m/s^2 * 104 = -1020)");
    // JSON: the header first, then readings.
    {
        const Bytes h = m.sample(2, 0);
        const auto j = nlohmann::json::parse(std::string(h.begin(), h.end()));
        check(j["format"] == "fpvos.recording" && j["version"] == 1 && j["tracks"]["video"] == 1 &&
              j["tracks"]["gpmf"] == 2 && j["tracks"]["meta"] == 3 && j["build"] == "rec_unified_test" &&
              j.contains("clock_valid") && j["air"]["camera_angle"] == 180 && j["source"] == "camera" && j["hud_in_picture"] == false, "the header sample at 0");
        unsigned prev = 0;
        bool spaced = true, msp = false, mode = false;
        for (unsigned i = 1; i < m.m.track[2].sample_count; i++) {
            unsigned ts = 0;
            const Bytes s = m.sample(2, i, &ts);
            const auto r = nlohmann::json::parse(std::string(s.begin(), s.end()));
            if (i > 1) spaced = spaced && ts - prev >= 9000;
            prev = ts;
            msp = msp || (r.contains("msp") && r["msp"][0][1] == 102);
            if (r.contains("text") && r["text"].value("flight.mode", "") == "ACRO")
                mode = std::abs((int)ts - 100 * 1500) <= 9000;
        }
        check(spaced && m.m.track[2].sample_count >= 6, "readings at most 10 a second");
        check(msp, "raw MSP responses in");
        check(mode, "a change lands at its picture's time");
    }
}

// The muxer itself, fragmented and never finalized, cut short anywhere: the
// recovery makes every track plain from what is whole.
void recovery_checks(const std::string& dir) {
    Bytes file;
    auto wr = [](int64_t off, const void* p, size_t n, void* t) -> int {
        Bytes& f = *static_cast<Bytes*>(t);
        if ((size_t)off + n > f.size()) f.resize(off + n);
        memcpy(f.data() + off, p, n);
        return 0;
    };
    MP4E_mux_t* mux = MP4E_open(0, 1, &file, wr);
    mp4_h26x_writer_t v{};
    mp4_h26x_write_init(&v, mux, 64, 64, 1);
    const int g = MP4E_add_meta_track(mux, 90000, "gpmd", nullptr, "fpvOS GPMF");
    const int j = MP4E_add_meta_track(mux, 90000, "mett", dvr::rec::kMetaMime, "fpvOS meta");
    for (const auto& p : recording_ps) mp4_h26x_write_nal(&v, p.data(), (int)p.size(), 1500);
    const char hdr[] = "{\"format\":\"fpvos.recording\"}";
    MP4E_put_sample_at(mux, j, hdr, sizeof hdr - 1, 0, 9000, MP4E_SAMPLE_RANDOM_ACCESS);   // before the moov: kept back
    for (int k = 0; k < 300; k++) {
        const Bytes au = picture(k, false);
        mp4_h26x_write_nal(&v, au.data(), (int)au.size(), 1500);
        if (k % 60 == 59) {
            const Bytes s = dvr::rec::gpmf_sample(k / 60 * 1000000ull, 1, 1, {{1, 2, 3}}, {{4, 5, 6}});
            MP4E_put_sample_at(mux, g, s.data(), (int)s.size(), (uint64_t)(k / 60) * 90000, 90000, MP4E_SAMPLE_RANDOM_ACCESS);
        }
        if (k == 100 || k == 200) {
            const char r[] = "{\"x\":1}";
            MP4E_put_sample_at(mux, j, r, sizeof r - 1, (uint64_t)k * 1500, 9000, MP4E_SAMPLE_RANDOM_ACCESS);
        }
    }
    MP4E_flush(mux);            // the last picture out; no close: as a power cut leaves it
    const size_t full = file.size();
    int cuts_ok = 0, cuts = 0;
    for (double at : {0.34, 0.5, 0.661, 0.8, 1.0}) {
        const std::string p = dir + "/cut-" + std::to_string((int)(at * 1000)) + ".mp4";
        {
            std::ofstream o(p, std::ios::binary);
            o.write((const char*)file.data(), (std::streamsize)(full * at));
        }
        cuts++;
        if (!dvr_finalize_fragmented(p)) continue;
        Mp4 m(p);
        const auto kinds = track_kinds(m.f);
        const unsigned pics = m.ok ? m.m.track[0].sample_count : 0;
        // Every GPMF second whose fragment made it, the JSON header, and the
        // pictures up to the cut.
        bool ok = m.ok && pics > 0 && kinds.size() >= 2 && kinds[0] == "vide/hvc1" && kinds.back().rfind("meta/mett", 0) == 0;
        if (ok && at == 1.0) ok = pics == 300 && m.m.track_count == 3 && m.m.track[1].sample_count == 5 &&
                                  m.m.track[2].sample_count == 3;
        // A metadata track lasts as long as the video: its index has no gap.
        if (ok) {
            unsigned ts = 0, dur = 0, vt = 0, vd = 0;
            m.sample(0, pics - 1, &vt, &vd);
            const unsigned jt = m.m.track_count - 1;
            m.sample(jt, m.m.track[jt].sample_count - 1, &ts, &dur);
            ok = ts + dur == vt + vd;
        }
        cuts_ok += ok;
        if (!ok) printf("     cut at %.3f: %u pictures, %zu tracks\n", at, pics, kinds.size());
    }
    check(cuts_ok == cuts, "a fragmented file cut short anywhere recovers, every track to the video's end");
    MP4E_close(mux);
    mp4_h26x_write_close(&v);
    // Video only, as before: the recovery still takes a one-track file.
    Bytes one;
    MP4E_mux_t* m1 = MP4E_open(0, 1, &one, wr);
    mp4_h26x_writer_t v1{};
    mp4_h26x_write_init(&v1, m1, 64, 64, 1);
    for (const auto& p : recording_ps) mp4_h26x_write_nal(&v1, p.data(), (int)p.size(), 1500);
    for (int k = 0; k < 30; k++) { const Bytes au = picture(k, false); mp4_h26x_write_nal(&v1, au.data(), (int)au.size(), 1500); }
    MP4E_flush(m1);
    {
        std::ofstream o(dir + "/cut-video-only.mp4", std::ios::binary);
        o.write((const char*)one.data(), (std::streamsize)one.size() - 10);
    }
    MP4E_close(m1);
    mp4_h26x_write_close(&v1);
    const bool fin = dvr_finalize_fragmented(dir + "/cut-video-only.mp4");
    Mp4 mv(dir + "/cut-video-only.mp4");
    check(fin && mv.ok && mv.m.track_count == 1 && mv.m.track[0].sample_count == 29,
          "a video-only file recovers as before (the cut picture dropped)");
}

// ---- remux: a recording of before, through CameraTrack -------------------------------------

std::string g_overlay;   // remux --overlay DIR: an overlay fixture (lvgl_overlay_test --fixture) on the same timeline
int remux(const std::string& in, const std::string& tel, const std::string& out, const std::string& cut) {
    Mp4 m(in);
    if (!m.ok || !m.m.track_count) { fprintf(stderr, "cannot read %s\n", in.c_str()); return 1; }
    const auto& t = m.m.track[0];
    // the hvcC's sets, Annex-B
    std::vector<std::vector<uint8_t>> ps;
    for (unsigned at = 23, a = 0; t.dsi_bytes > 23 && a < t.dsi[22]; a++) {
        const unsigned count = (t.dsi[at + 1] << 8) | t.dsi[at + 2];
        at += 3;
        for (unsigned i = 0; i < count; i++) {
            const unsigned n = (t.dsi[at] << 8) | t.dsi[at + 1];
            at += 2;
            std::vector<uint8_t> p{0, 0, 0, 1};
            p.insert(p.end(), t.dsi + at, t.dsi + at + n);
            ps.push_back(p);
            at += n;
        }
    }
    // the sidecar's states, applied as TelemetryReader does
    struct Line { uint64_t us; std::shared_ptr<media::TelemetrySample> s; };
    std::vector<Line> lines;
    if (!tel.empty()) {
        std::ifstream f(tel);
        std::string l;
        media::TelemetrySample st;
        while (std::getline(f, l)) {
            nlohmann::json j;
            try { j = nlohmann::json::parse(l); } catch (...) { continue; }
            if (!j.contains("t_us")) continue;
            const bool full = j.value("type", "") == "snapshot";
            if (full) { st.values.clear(); st.text.clear(); }
            const auto& d = j["data"];
            if (d.contains("values"))
                for (auto it = d["values"].begin(); it != d["values"].end(); ++it) {
                    if (it->is_null()) st.values.erase(it.key()); else st.values[it.key()] = it->get<double>();
                }
            if (d.contains("text"))
                for (auto it = d["text"].begin(); it != d["text"].end(); ++it) {
                    if (it->is_null()) st.text.erase(it.key()); else st.text[it.key()] = it->get<std::string>();
                }
            lines.push_back({j["t_us"].get<uint64_t>(), std::make_shared<media::TelemetrySample>(st)});
        }
    }
    const unsigned w = t.SampleDescription.video.width, h = t.SampleDescription.video.height;
    const std::string target = cut.empty() ? out : cut;
    Recording r(t.object_type_indication == MP4_OBJECT_TYPE_HEVC, 60);
    r.inbox->set_header([] { return header_json(0); });   // as the reference: the camera angle not applied
    // The HUD overlay track as the receivers write it (app/overlay_recording.hpp): registered before REC,
    // its samples given as the pictures pass their time.
    struct Ov { uint64_t t; size_t off, size; bool sync; };
    std::vector<Ov> ov;
    Bytes ov_bytes;
    int ov_track = -1;
    if (!g_overlay.empty()) {
        std::ifstream jf(g_overlay + "/index.json");
        const nlohmann::json j = nlohmann::json::parse(jf);
        for (const auto& e : j["samples"]) ov.push_back({e["t_us"].get<uint64_t>(), e["offset"].get<size_t>(), e["size"].get<size_t>(), e["sync"].get<bool>()});
        std::ifstream bf(g_overlay + "/samples.bin", std::ios::binary);
        ov_bytes.assign(std::istreambuf_iterator<char>(bf), {});
        ov_track = r.inbox->add_track("mett", dvr::rec::kOverlayMime, "fpvOS overlay");
    }
    size_t oi = 0;
    if (!r.open(target, (int)w, (int)h, ps)) { fprintf(stderr, "cannot open %s\n", target.c_str()); return 1; }
    const uint64_t base = 1000000000ull;
    size_t li = 0;
    uint64_t ticks = 0;
    const unsigned n = t.sample_count, cut_at = cut.empty() ? n : n * 2 / 3;
    for (unsigned i = 0; i < cut_at; i++) {
        unsigned ts = 0, dur = 0;
        const Bytes s = m.sample(0, i, &ts, &dur);
        Bytes au;
        for (size_t at = 0; at + 4 <= s.size();) {
            const size_t len = ((size_t)s[at] << 24) | (s[at + 1] << 16) | (s[at + 2] << 8) | s[at + 3];
            if (at + 4 + len > s.size()) break;
            const uint8_t sc[4] = {0, 0, 0, 1};
            au.insert(au.end(), sc, sc + 4);
            au.insert(au.end(), s.begin() + at + 4, s.begin() + at + 4 + len);
            at += 4 + len;
        }
        // The readings reached the recorder as this picture did: those up to its time.
        const uint64_t us = ticks * 100 / 9;
        while (li < lines.size() && lines[li].us <= us) { r.inbox->put_readings(lines[li].s, base + lines[li].us); li++; }
        for (; oi < ov.size() && ov[oi].t <= us; oi++)
            r.inbox->put_sample(ov_track, Bytes(ov_bytes.begin() + ov[oi].off, ov_bytes.begin() + ov[oi].off + ov[oi].size), base + ov[oi].t, 0, ov[oi].sync);
        if (r.track.write_picture(au.data(), au.size(), (int)dur, base + us) != MP4E_STATUS_OK)
            fprintf(stderr, "picture %u refused\n", i);
        ticks += dur;
    }
    while (li < lines.size()) { r.inbox->put_readings(lines[li].s, base + lines[li].us); li++; }
    if (!cut.empty()) {
        // the power cut: the writer stops where the card had it, the muxer never closes
        r.writer->finish();      // what reached the card stays; the muxer's later writes fail
        r.close();
        const bool ok = dvr_finalize_fragmented(cut);
        printf("%s: recovered %s\n", cut.c_str(), ok ? "yes" : "NO");
        return ok ? 0 : 1;
    }
    r.close();
    printf("%s: %u pictures, %zu sidecar lines\n", out.c_str(), n, lines.size());
    return 0;
}

}  // namespace

const uint8_t* kestrel_uuid_bytes() { return (const uint8_t*)dvr::rec::kImuUuid; }

// A recording of the screen (the VRX Pro's): the same file with the JSON
// track alone - the readings and the MSP, the header saying which it is - and
// neither the GPMF track nor the HUD's overlay (its picture has the HUD).
void screen_checks(const std::string& dir) {
    const std::string path = dir + "/screen.mp4";
    const int pictures = 2 * 60;
    {
        Recording r(true, 60);
        const int overlay = r.inbox->add_track("mett", "application/vnd.fpvos.overlay", "fpvOS overlay");
        r.inbox->set_header([] { return header_json(0); });
        check(r.open(path, 64, 64, recording_ps, true, true), "a screen recording opens");
        check(r.track.gyro_track() < 0 && r.track.meta_track() == 1, "screen: video and JSON only");
        check(r.inbox->recording() && !r.inbox->takes_samples(), "screen: readings taken, the overlay's samples not");
        int refused = 0;
        for (int k = 0; k < pictures; k++) {
            const uint64_t mono = 2000000000ull + k * 16667ull;
            auto s = std::make_shared<media::TelemetrySample>();
            s->values["flight.cell_v"] = 4.0 + (k / 30) * 0.01;
            r.inbox->put_readings(s, mono);
            if (k % 10 == 0) {
                const uint8_t raw[18] = {1, 2, 3};
                r.inbox->put_msp(102, raw, sizeof raw, mono);
            }
            r.inbox->put_sample(overlay, std::vector<uint8_t>(64, 7), mono, 16667, k == 0);
            const Bytes au = picture(k, false);
            refused += r.track.write_picture(au.data(), au.size(), 1500, mono) != MP4E_STATUS_OK;
        }
        r.close();
        check(!refused, "screen: every picture taken");
    }
    Mp4 m(path);
    check(m.ok, "screen: the file reads back");
    if (!m.ok) return;
    const auto kinds = track_kinds(m.f);
    check(kinds.size() == 2 && kinds[0] == "vide/hvc1" && kinds[1] == "meta/mett:application/vnd.fpvos.meta+json",
          "screen: two tracks, hvc1 and the JSON");
    check(m.m.track[0].sample_count == (unsigned)pictures, "screen: every picture a sample");
    const Bytes h = m.sample(1, 0);
    const auto j = nlohmann::json::parse(std::string(h.begin(), h.end()));
    check(j["format"] == "fpvos.recording" && j["source"] == "screen" && j["hud_in_picture"] == true && j["tracks"]["video"] == 1 &&
          j["tracks"]["gpmf"].is_null() && j["tracks"]["overlay"].is_null() && j["tracks"]["meta"] == 2 &&
          j["build"] == "rec_unified_test", "screen: the header says so, and which tracks");
    bool msp = false, volts = false;
    for (unsigned i = 1; i < m.m.track[1].sample_count; i++) {
        const Bytes s = m.sample(1, i);
        const auto r = nlohmann::json::parse(std::string(s.begin(), s.end()));
        msp = msp || (r.contains("msp") && r["msp"][0][1] == 102);
        volts = volts || r.dump().find("flight.cell_v") != std::string::npos;
    }
    check(m.m.track[1].sample_count >= 4 && msp && volts, "screen: the readings and the MSP in");
}

int main(int argc, char** argv) {
    std::vector<char*> args;
    for (int i = 0; i < argc; i++) {
        if (std::string(argv[i]) == "--overlay" && i + 1 < argc) { g_overlay = argv[++i]; continue; }
        args.push_back(argv[i]);
    }
    argc = (int)args.size();
    argv = args.data();
    if (argc >= 4 && std::string(argv[1]) == "remux") {
        const bool tel = argc >= 5 && std::string(argv[3]).find(".jsonl") != std::string::npos;
        const std::string in = argv[2], t = tel ? argv[3] : "", out = argv[tel ? 4 : 3];
        const std::string cut = argc > (tel ? 5 : 4) ? argv[tel ? 5 : 4] : "";
        int rc = remux(in, t, out, "");
        if (!rc && !cut.empty()) rc = remux(in, t, out, cut);
        return rc;
    }
    std::string dir;
    if (argc >= 3 && std::string(argv[1]) == "keep") {
        dir = argv[2];
        std::filesystem::create_directories(dir);
    } else {
        char tmp[] = "rec-unified-test-XXXXXX";
        if (!mkdtemp(tmp)) return 1;
        dir = tmp;
    }
    unit_checks();
    recording_checks(dir);
    screen_checks(dir);
    recovery_checks(dir);
    if (argc < 3) std::filesystem::remove_all(dir);
    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
