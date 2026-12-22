// dvr/strips_recording.hpp: a STREAM recording made from the joined strips.
// The screen has each picture before the encoder is offered it; the encoder
// is offered pictures only while recording, and only takes them when idle;
// its pictures reach the recording from its first keyframe on, the parameter
// sets first (again at each new recording), with the air unit's IMU SEI of
// the same picture after them; a new recording starts the encoder anew.
#include "dvr/strips_recording.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) failures++;
}

struct Screen : hal::FrameSink {
    std::vector<int64_t> shown;
    int flushes = 0;
    void queue_frame(std::shared_ptr<DecodedUnit> du) override { shown.push_back((int64_t)du->pts); }
    void request_flush() override { flushes++; }
};

struct Target : RecordingTarget {
    bool rec = false;
    uint64_t sess = 0;
    std::vector<std::vector<std::vector<uint8_t>>> ps;
    std::vector<std::vector<uint8_t>> fed;
    std::vector<uint64_t> fed_us;
    bool is_recording() const override { return rec; }
    uint64_t session() const override { return sess; }
    void set_parameter_sets(const std::vector<std::vector<uint8_t>>& p) override { ps.push_back(p); }
    void feed(std::shared_ptr<std::vector<uint8_t>> d, uint64_t us) override { fed.push_back(*d); fed_us.push_back(us); }
    void feed(const bus::PictureRef&, uint64_t) override {}
};

struct FakeEncoder : dvr::PictureEncoder {
    Output out;
    Screen* screen = nullptr;
    bool busy = false, failed_ = false;
    int closes = 0, releases = 0, prepares = 0, prepared_fps = 0;
    void prepare(const DecodedUnit&, int fps) override { prepares++; prepared_fps = fps; }
    std::vector<int64_t> offered;
    size_t shown_at_offer = 0;
    bool offer(const std::shared_ptr<DecodedUnit>& du, uint64_t, int) override {
        if (busy || failed_) return false;
        offered.push_back((int64_t)du->pts);
        shown_at_offer = screen ? screen->shown.size() : 0;
        return true;
    }
    void new_stream() override { closes++; }
    void release() override { releases++; }
    bool failed() const override { return failed_; }
    // The encoder's output for picture pic.
    void emit(int64_t pic, bool key, uint64_t us) {
        Coded c;
        c.au = std::make_shared<std::vector<uint8_t>>();
        auto nal = [&](int type, uint8_t body) {
            const uint8_t h[6] = {0, 0, 0, 1, (uint8_t)(type << 1), 1};
            c.au->insert(c.au->end(), h, h + 6);
            c.au->push_back(body);
        };
        if (key) { nal(32, 0xa0); nal(33, 0xa1); nal(34, 0xa2); nal(19, 0xb0); }
        else nal(1, 0xb1);
        c.us = us;
        c.pic = pic;
        c.key = key;
        out(std::move(c));
    }
};

std::shared_ptr<DecodedUnit> picture(int64_t pic, uint64_t us) {
    auto du = std::make_shared<DecodedUnit>();
    du->pts = (uint64_t)pic;
    du->recv_ts = us;
    du->has_prime_fd = true;
    du->prime_fd = 3;
    return du;
}

bool contains(const std::vector<uint8_t>& v, const std::vector<uint8_t>& part) {
    if (part.size() > v.size()) return false;
    for (size_t i = 0; i + part.size() <= v.size(); i++)
        if (std::equal(part.begin(), part.end(), v.begin() + (long)i)) return true;
    return false;
}
}  // namespace

int main() {
    auto screen = std::make_shared<Screen>();
    Target target;
    FakeEncoder* enc = nullptr;
    dvr::StripsRecording rec(screen, target, [&](dvr::PictureEncoder::Output out) {
        auto e = std::unique_ptr<FakeEncoder>(new FakeEncoder);
        e->out = std::move(out);
        e->screen = screen.get();
        enc = e.get();
        return std::unique_ptr<dvr::PictureEncoder>(std::move(e));
    });
    check(rec.available(), "an encoder that has not failed: recordings made from the strips");

    // Not recording: the screen alone.
    uint64_t us = 1000000;
    for (int64_t p = 0; p < 5; p++, us += 16667) rec.queue_frame(picture(p, us));
    check(screen->shown.size() == 5, "every picture on the screen");
    check(enc->offered.empty(), "not recording: nothing offered to the encoder");

    // REC: offered, after the screen has it.
    target.rec = true;
    target.sess = 1;
    rec.queue_frame(picture(5, us));
    us += 16667;
    check(enc->offered.size() == 1 && enc->offered[0] == 5, "recording: the picture offered");
    check(enc->shown_at_offer == 6, "the screen had it before the encoder was offered it");
    // Busy: left out, the screen unaffected.
    enc->busy = true;
    rec.queue_frame(picture(6, us));
    us += 16667;
    check(screen->shown.size() == 7 && enc->offered.size() == 1, "a busy encoder: left out, still on the screen");
    check(rec.skipped() == 1, "and counted");
    enc->busy = false;

    // Its output: nothing before a keyframe; sets first; the SEI joined.
    enc->emit(4, false, 1);
    check(target.fed.empty() && target.ps.empty(), "no picture before its first keyframe");
    const uint8_t sei_nal[] = {0x50, 0x01, 0x05, 0x10, 'k', 'a'};
    rec.sei(5, sei_nal, sizeof(sei_nal));
    enc->emit(5, true, 2000000);
    check(target.ps.size() == 1 && target.ps[0].size() == 3, "the keyframe's VPS, SPS, PPS to the recording");
    check(target.ps.size() == 1 && target.ps[0][1] == std::vector<uint8_t>({0, 0, 0, 1, 33 << 1, 1, 0xa1}),
          "each set whole, with its start code");
    check(target.fed.size() == 1 && target.fed_us[0] == 2000000, "the keyframe fed, timed by when it came");
    const std::vector<uint8_t> sei_annexb = {0, 0, 0, 1, 0x50, 0x01, 0x05, 0x10, 'k', 'a'};
    check(target.fed.size() == 1 && contains(target.fed[0], sei_annexb), "its IMU SEI after it");
    enc->emit(7, false, 2016667);
    check(target.fed.size() == 2 && !contains(target.fed[1], sei_annexb), "the next picture, no SEI not its own");
    check(target.ps.size() == 1, "the same sets not sent again");

    // REC off: the encoder closed; output after that not recorded.
    target.rec = false;
    rec.queue_frame(picture(8, us));
    us += 16667;
    check(enc->closes == 1, "REC off: the encoder closed");
    enc->emit(8, false, 3);
    check(target.fed.size() == 2, "nothing recorded after REC off");
    rec.queue_frame(picture(9, us));
    us += 16667;
    check(enc->closes == 1, "closed once");

    // A new recording: the sets again at its first keyframe.
    target.rec = true;
    target.sess = 2;
    rec.queue_frame(picture(10, us));
    us += 16667;
    enc->emit(10, true, 4);
    check(target.ps.size() == 2, "a new recording: the sets again at its first keyframe");
    check(target.fed.size() == 3, "and its keyframe fed");
    // A new session while open: the encoder starts anew (a keyframe).
    target.sess = 3;
    rec.queue_frame(picture(11, us));
    us += 16667;
    check(enc->closes == 2, "another recording while the encoder was open: closed, opened again");
    enc->emit(11, false, 5);
    check(target.fed.size() == 3, "its pictures before its own keyframe left out");

    // The joiner freeing its buffers: the encoder lets go first.
    rec.request_flush();
    check(enc->releases == 1 && screen->flushes == 1, "a flush: the encoder lets go, then the screen");

    // A flush leaves the encoder open: the recording's end still closes it.
    const int closed = enc->closes;
    rec.queue_frame(picture(12, us));
    us += 16667;
    check(enc->closes == closed, "a flush while recording: the same stream goes on");
    rec.request_flush();
    target.rec = false;
    rec.queue_frame(picture(13, us));
    us += 16667;
    check(enc->closes == closed + 1, "REC off after a flush: the encoder closed");
    // Stopped with no picture after it (the link gone): the app's loop says so.
    target.rec = true;
    target.sess = 31;
    rec.queue_frame(picture(14, us));
    us += 16667;
    rec.ended();
    check(enc->closes == closed + 1, "still recording: ended() leaves the encoder open");
    target.rec = false;
    rec.ended();
    rec.ended();
    check(enc->closes == closed + 2, "REC off with no picture after it: closed, once");
    // Stopped, then a flush (playback): closed too.
    target.rec = true;
    target.sess = 32;
    rec.queue_frame(picture(15, us));
    us += 16667;
    target.rec = false;
    rec.request_flush();
    check(enc->closes == closed + 3, "REC off, then a flush with no picture between: closed");
    target.rec = true;

    // Whole pictures (the decoder's): their IMU SEI come by the air unit's
    // capture stamp (SeiTap on the radio's video), not a picture number.
    {
        auto whole = [&](int64_t pic, uint64_t air_cap) {
            auto du = picture(pic, us);
            du->slices = std::make_shared<SliceTimes>();
            du->slices->air_cap_us = air_cap;
            us += 16667;
            return du;
        };
        target.sess = 4;
        enc->busy = false;
        rec.queue_frame(whole(20, 900000));
        enc->emit(20, true, 6);
        const size_t before = target.fed.size();
        rec.queue_frame(whole(21, 916667));
        dvr::SeiTap tap(std::shared_ptr<dvr::StripsRecording>(std::shared_ptr<void>(), &rec));
        const uint8_t imu[] = {0x50, 0x01, 0x05, 0x10, 'w', 'h'};
        tap.on_suffix_sei(imu, sizeof(imu), 916667);
        tap.on_suffix_sei(imu, sizeof(imu), 933334);   // a later picture's: not this one's
        check(!tap.wants_pictures(), "the SEI tap has the radio build no pictures for it");
        enc->emit(21, false, 7);
        const std::vector<uint8_t> imu_annexb = {0, 0, 0, 1, 0x50, 0x01, 0x05, 0x10, 'w', 'h'};
        check(target.fed.size() == before + 1 && contains(target.fed.back(), imu_annexb),
              "a whole picture: its IMU SEI found by its capture stamp, after it");
        check(target.fed.back().size() == 7 + imu_annexb.size(), "only its own SEI, once");
        rec.queue_frame(whole(22, 950000));
        enc->emit(22, false, 8);
        check(!contains(target.fed.back(), imu_annexb), "a picture with no SEI of its own gets none");
    }

    // The encoder opened ahead of REC: once pictures have settled, given back
    // when told, at a flush or for another camera mode, and used by REC.
    {
        target.rec = false;
        auto some = [&](int n, uint32_t w = 0, uint64_t step = 16667) {
            for (int i = 0; i < n; i++, us += step) { auto du = picture(100, us); du->width = w; rec.queue_frame(du); }
        };
        const int N = dvr::StripsRecording::kSettled;
        some(3 * N);
        check(enc->prepares == 0, "not opened ahead unless allowed");
        rec.allow_ahead(true);
        some(N - 1);
        check(enc->prepares == 0, "nor before the pictures have settled");
        some(N);
        check(enc->prepares == 1 && enc->prepared_fps == 60, "settled: opened ahead, once, at their rate");
        int c = enc->closes;
        const size_t before = enc->offered.size();
        target.rec = true;
        target.sess = 50;
        some(3);
        check(enc->closes == c && enc->offered.size() == before + 3, "REC: used as it is, from the first picture");
        target.rec = false;
        some(1);
        check(enc->closes == c + 1, "REC off: closed, so the next starts on a keyframe");
        some(N);
        check(enc->prepares == 2, "and opened ahead again");
        rec.ended();
        check(enc->closes == c + 1, "ended() leaves one opened ahead alone");
        rec.allow_ahead(false);
        check(enc->closes == c + 2, "no longer allowed: its memory given back");
        some(2 * N);
        check(enc->prepares == 2 && enc->closes == c + 2, "and left closed");
        rec.allow_ahead(true);
        some(N);
        rec.request_flush();
        check(enc->prepares == 3 && enc->closes == c + 3, "a flush: given back");
        some(N);
        check(enc->prepares == 4, "and opened again once settled");
        some(1, 1280);
        check(enc->closes == c + 4, "another camera mode: closed");
        some(N, 1280);
        check(enc->prepares == 5, "and opened for that one");
        target.rec = true;
        target.sess = 51;
        some(1, 1920);
        check(enc->closes == c + 5, "REC with another mode's pictures: opened anew");
        target.rec = false;
        some(1, 1920);
        some(N + 60, 1920, 10000);
        check(enc->prepared_fps == 100, "another rate: opened for it");
        rec.allow_ahead(false);
    }

    // A camera mode too fast to encode beside the live picture: the stream
    // recorded as it comes, the encoder closed; back to it for a slower one.
    {
        using R = dvr::StripsRecording;
        check(!R::too_fast(1080, 60) && !R::too_fast(720, 60) && !R::too_fast(720, 120) && !R::too_fast(0, 0),
              "1080p60, 720p60 and 720p120 are encoded");
        check(R::too_fast(1080, 100) && R::too_fast(864, 120) && R::too_fast(864, 144), "1080p100, 864p120 and 864p144 are not");
        target.rec = false;
        rec.queue_frame(picture(200, us));
        rec.camera_mode(1080, 60);
        check(rec.available(), "1080p60: made from the decoded pictures");
        target.rec = true;
        target.sess = 60;
        rec.queue_frame(picture(201, us += 16667));
        enc->emit(201, true, 9);
        const size_t fed = target.fed.size(), sets = target.ps.size(), off = enc->offered.size(), shown = screen->shown.size();
        const int c = enc->closes;
        rec.camera_mode(0, 0);
        check(rec.available() && enc->closes == c, "a mode not known: nothing changes");
        rec.camera_mode(1080, 100);
        check(!rec.available() && enc->closes == c, "1080p100 while recording: the stream asked for at once, nothing waited for");
        enc->emit(201, false, 10);
        check(target.fed.size() == fed, "nothing more of the encoder's from then on");
        rec.ended();
        rec.ended();
        check(enc->closes == c + 1, "and the encoder closed, once");
        rec.queue_frame(picture(202, us += 10000));
        enc->emit(201, false, 10);
        check(enc->offered.size() == off && screen->shown.size() == shown + 1, "its pictures on the screen only");
        check(target.fed.size() == fed, "a late one of the encoder's is not mixed in");
        rec.allow_ahead(true);
        const int p = enc->prepares;
        target.rec = false;
        for (int i = 0; i < 2 * R::kSettled; i++) rec.queue_frame(picture(203, us += 10000));
        check(enc->prepares == p, "no encoder opened ahead at that mode");
        target.rec = true;
        rec.camera_mode(1080, 60);
        rec.camera_mode(1080, 60);
        rec.queue_frame(picture(204, us += 16667));
        check(rec.available() && enc->offered.size() == off + 1, "1080p60 again: offered again");
        enc->emit(204, false, 11);
        check(target.fed.size() == fed, "nothing before its keyframe: the file has the stream's sets");
        enc->emit(205, true, 12);
        check(target.ps.size() == sets + 1 && target.fed.size() == fed + 1, "its own sets again, then its keyframe");
        // Late pictures no longer move the rate the encoder is opened for.
        target.rec = false;
        rec.queue_frame(picture(206, us += 16667));
        for (int i = 0; i < R::kSettled; i++) rec.queue_frame(picture(207, us += 16667));
        const int p2 = enc->prepares, c2 = enc->closes;
        for (int i = 0; i < 40; i++) rec.queue_frame(picture(208, us += i % 2 ? 4000 : 24000));
        check(enc->prepared_fps == 60 && enc->prepares == p2 && enc->closes == c2, "uneven pictures: not opened again");
        rec.allow_ahead(false);
    }

    // A failed encoder: recordings switch the air unit again.
    enc->failed_ = true;
    check(!rec.available(), "a failed encoder: not available");

    printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
