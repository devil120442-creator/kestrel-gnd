#include "dvr/camera_track.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "dvr/dvr_library.hpp"
#include "dvr/rec_tracks.hpp"
#include "dvr/writer.hpp"
#include "hal/analog_view.hpp"
#include "system/recorded_telemetry.hpp"
#include "third_party/minimp4.h"
#include "third_party/nlohmann/json.hpp"

namespace dvr {

uint64_t rec_now_us() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

// ---- RecInbox ---------------------------------------------------------------------------

namespace {
constexpr size_t kMaxSampleBytes = 16u << 20;   // queued for the recorder's thread, at most
constexpr size_t kMaxReadings = 256;
constexpr size_t kMaxMsp = 4096;
}

int RecInbox::add_track(const std::string& entry, const std::string& mime, const std::string& handler_name) {
    std::lock_guard<std::mutex> l(m_);
    if (entry.size() != 4) return -1;
    tracks_.push_back({entry, mime, handler_name});
    return int(tracks_.size()) - 1;
}

void RecInbox::put_sample(int handle, std::vector<uint8_t> bytes, uint64_t mono_us, uint32_t dur_us, bool sync) {
    if (!takes_samples()) return;
    std::lock_guard<std::mutex> l(m_);
    if (handle < 0 || handle >= int(tracks_.size()) || sample_bytes_ + bytes.size() > kMaxSampleBytes) {
        dropped_++;
        return;
    }
    sample_bytes_ += bytes.size();
    samples_.push_back({handle, std::move(bytes), mono_us, dur_us, sync});
}

void RecInbox::put_readings(std::shared_ptr<const media::TelemetrySample> s, uint64_t mono_us) {
    if (!recording_ || !s) return;
    std::lock_guard<std::mutex> l(m_);
    if (readings_.size() >= kMaxReadings) readings_.pop_front();   // the newest are what count
    readings_.push_back({std::move(s), mono_us});
}

void RecInbox::put_msp(uint16_t cmd, const uint8_t* p, size_t n, uint64_t mono_us) {
    if (!recording_) return;
    std::lock_guard<std::mutex> l(m_);
    if (msp_.size() >= kMaxMsp) { dropped_++; return; }
    msp_.push_back({cmd, std::vector<uint8_t>(p, p + n), mono_us});
}

void RecInbox::set_header(std::function<std::string()> f) {
    std::lock_guard<std::mutex> l(m_);
    header_ = std::move(f);
}

uint64_t RecInbox::dropped() const {
    std::lock_guard<std::mutex> l(m_);
    return dropped_;
}

void RecInbox::take(Taken& out) {
    std::lock_guard<std::mutex> l(m_);
    out.samples.assign(std::make_move_iterator(samples_.begin()), std::make_move_iterator(samples_.end()));
    out.readings.assign(std::make_move_iterator(readings_.begin()), std::make_move_iterator(readings_.end()));
    out.msp.assign(std::make_move_iterator(msp_.begin()), std::make_move_iterator(msp_.end()));
    samples_.clear();
    readings_.clear();
    msp_.clear();
    sample_bytes_ = 0;
}

std::vector<RecInbox::Track> RecInbox::tracks() const {
    std::lock_guard<std::mutex> l(m_);
    return tracks_;
}

std::string RecInbox::header() const {
    std::function<std::string()> f;
    {
        std::lock_guard<std::mutex> l(m_);
        f = header_;
    }
    return f ? f() : std::string();
}

// ---- CameraTrack ------------------------------------------------------------------------

struct CameraTrack::Mux {
    MP4E_mux_t* mux = nullptr;
    mp4_h26x_writer_t video{};
};

CameraTrack::CameraTrack(bool hevc, int fps)
    : hevc_(hevc), nominal_(90000 / (fps > 0 ? fps : 60)), params_(hevc) {}

CameraTrack::~CameraTrack() { close(); }

bool CameraTrack::is_open() const { return mux_ != nullptr; }

bool CameraTrack::refused(int status) { return status != MP4E_STATUS_OK && status != MP4E_STATUS_BAD_ARGUMENTS; }

bool CameraTrack::open(DvrWriter* writer, int w, int h, bool fragmented, const std::string& comment) {
    close();
    pictures_ = 0;
    params_.new_file();
    if (inbox_) inbox_->file_opened();
    stream_size(w, h);
    auto m = std::make_unique<Mux>();
    m->mux = MP4E_open(0 /*sequential_mode*/, fragmented ? 1 : 0, writer,
                       [](int64_t off, const void* p, size_t n, void* token) {
                           return static_cast<DvrWriter*>(token)->write(off, p, n);
                       });
    // MP4E_open returns NULL when the file refuses its first write (a full
    // card), and add_track would dereference it before checking.
    if (!m->mux) return false;
    if (fragmented) MP4E_set_finalize(m->mux);
    // (A screen recording: above 60 fps only - Apple's players took those for slow motion.)
    if (!screen_ || nominal_ < 90000 / 60) MP4E_set_full_frame_rate(m->mux);
    if (!comment.empty()) MP4E_set_text_comment(m->mux, comment.c_str());
    if (mp4_h26x_write_init(&m->video, m->mux, w, h, hevc_) != MP4E_STATUS_OK) {
        MP4E_close(m->mux);
        return false;
    }
    mux_ = std::move(m);
    ticks_ = last_mono_ = last_mono_ticks_ = 0;
    open_data_tracks();
    return true;
}

// The data tracks, after the video (track 1): the GPMF (2), the inbox's own
// (the overlay, 3), the JSON metadata (4), the audio where one is set (5) -
// and the header at t = 0, naming them all. Every track must be in the
// moov, which goes out with the first picture; the GPMF track stays empty
// without an air unit that sends its IMU, the audio track without packets,
// and an empty track is not in the file once it is made plain.
void CameraTrack::open_data_tracks() {
    gyro_.reset();
    meta_.reset();
    gyro_id_ = meta_id_ = audio_id_ = -1;
    extra_ids_.clear();
    if (!inbox_ && !audio_) return;
    MP4E_mux_t* mux = mux_->mux;
    nlohmann::json tracks = {{"video", 1}, {"gpmf", nullptr}, {"overlay", nullptr}, {"audio", nullptr}};
    if (inbox_) {
        if (!screen_) gyro_id_ = MP4E_add_meta_track(mux, 90000, "gpmd", nullptr, "fpvOS GPMF");
        if (gyro_id_ >= 0) {
            gyro_ = std::make_unique<rec::GyroTrack>();
            tracks["gpmf"] = gyro_id_ + 1;
        }
        for (const RecInbox::Track& t : screen_ ? std::vector<RecInbox::Track>() : inbox_->tracks()) {
            const int id = MP4E_add_meta_track(mux, 90000, t.entry.c_str(), t.mime.c_str(), t.handler.c_str());
            extra_ids_.push_back(id);
            if (id < 0) continue;
            if (t.mime == rec::kOverlayMime) tracks["overlay"] = id + 1;
            else tracks["other"][t.mime.empty() ? t.entry : t.mime] = id + 1;
        }
        meta_id_ = MP4E_add_meta_track(mux, 90000, "mett", rec::kMetaMime, "fpvOS meta");
        if (meta_id_ >= 0) {
            meta_ = std::make_unique<rec::MetaJson>();
            tracks["meta"] = meta_id_ + 1;
        }
    }
    if (audio_) {
        MP4E_track_t at{};
        at.object_type_indication = 0x40;   // AAC
        std::memcpy(at.language, "und", 4);
        at.track_media_kind = e_audio;
        at.time_scale = audio_->timescale;
        at.default_duration = audio_->default_duration;
        at.u.a.channelcount = audio_->channels;
        audio_id_ = MP4E_add_track(mux, &at);
        if (audio_id_ >= 0) {
            if (!audio_->dsi.empty())
                MP4E_set_dsi(mux, audio_id_, audio_->dsi.data(), int(audio_->dsi.size()));
            tracks["audio"] = audio_id_ + 1;
        }
    }
    if (!meta_) return;

    nlohmann::json h = nlohmann::json::object();
    const std::string given = inbox_->header();
    if (!given.empty()) {
        try {
            h = nlohmann::json::parse(given);
        } catch (const std::exception& e) {
            printf("DVR: recording header not taken: %s\n", e.what());
        }
        if (!h.is_object()) h = nlohmann::json::object();
    }
    nlohmann::json out = {{"format", "fpvos.recording"}, {"version", 1}, {"source", screen_ ? "screen" : "camera"}};
    // A recording of the screen has the HUD in its picture: there is no
    // overlay track, and a reader says so instead of "no HUD".
    out["hud_in_picture"] = screen_;
    const std::time_t wall = std::time(nullptr);
    const bool clock_valid = !dvr_lib::clock_unset(int64_t(wall));
    if (clock_valid) {
        std::tm tm{};
        localtime_r(&wall, &tm);
        char iso[40];
        strftime(iso, sizeof iso, "%Y-%m-%dT%H:%M:%S%z", &tm);
        out["started"] = iso;
    } else {
        out["started"] = nullptr;
    }
    out["clock_valid"] = clock_valid;
    for (auto it = h.begin(); it != h.end(); ++it)
        if (!out.contains(it.key())) out[it.key()] = it.value();
    out["tracks"] = tracks;
    // The camera angle turns the gyro's axes with the picture.
    int angle = 0;
    for (const char* k : {"air", "imu"}) {
        const auto o = out.find(k);
        if (o != out.end() && o->is_object()) {
            const auto a = o->find("camera_angle");
            if (a != o->end() && a->is_number()) angle = a->get<int>();
        }
    }
    if (gyro_) gyro_->set_camera_angle(angle);
    const std::string j = out.dump();
    MP4E_put_sample_at(mux, meta_id_, j.data(), int(j.size()), 0, 1, MP4E_SAMPLE_RANDOM_ACCESS);
    meta_->header_written();
}

uint64_t CameraTrack::to_ticks(uint64_t mono_us) const {
    if (!mono_us || !last_mono_) return ticks_;
    if (mono_us >= last_mono_) return last_mono_ticks_ + (mono_us - last_mono_) * 9 / 100;
    const uint64_t back = (last_mono_ - mono_us) * 9 / 100;
    return back > last_mono_ticks_ ? 0 : last_mono_ticks_ - back;
}

// The inbox's readings, MSP and samples, on the timeline. A readings
// snapshot first lets what is due before it go out: a sample holds the
// readings up to its own time, none later.
void CameraTrack::take_inbox() {
    if (!inbox_ || !mux_) return;
    RecInbox::Taken in;
    inbox_->take(in);
    MP4E_mux_t* mux = mux_->mux;
    for (const auto& m : in.msp)
        if (meta_) meta_->msp(to_ticks(m.mono_us) * 100 / 9, m.cmd, m.p.data(), m.p.size());
    // The HUD's snapshots come one a UI frame (60 a second), the track keeps
    // a sample per 100 ms at most: only each 100 ms's last snapshot is
    // compared (a newer one holds every value an older one in the same 100 ms
    // had or changed to) - a sixth of the work.
    for (const auto& r : in.readings) {
        if (!meta_) break;
        // no later than the video so far: a sample past the end of the file
        // would make its track the longer
        const uint64_t t = std::min(to_ticks(r.mono_us), ticks_ ? ticks_ - 1 : 0);
        if (held_reading_ && t / rec::MetaJson::kMinGap != held_reading_t_ / rec::MetaJson::kMinGap) apply_held_reading();
        held_reading_ = r.s;
        held_reading_t_ = t;
    }
    for (const auto& s : in.samples) {
        if (s.handle < 0 || s.handle >= int(extra_ids_.size()) || extra_ids_[s.handle] < 0) continue;
        const int dur = std::max(1, int(uint64_t(s.dur_us) * 9 / 100));
        MP4E_put_sample_at(mux, extra_ids_[s.handle], s.bytes.data(), int(s.bytes.size()), to_ticks(s.mono_us), dur,
                           s.sync ? MP4E_SAMPLE_RANDOM_ACCESS : MP4E_SAMPLE_DEFAULT);
    }
}

void CameraTrack::apply_held_reading() {
    if (!held_reading_ || !meta_ || !mux_) { held_reading_.reset(); return; }
    std::string j;
    uint64_t at = 0;
    if (meta_->take(held_reading_t_, j, at))
        MP4E_put_sample_at(mux_->mux, meta_id_, j.data(), int(j.size()), at, 1, MP4E_SAMPLE_RANDOM_ACCESS);
    meta_->readings(held_reading_t_, *held_reading_);
    held_reading_.reset();
}

// The GPMF seconds and JSON samples the video has reached; final: all of it.
void CameraTrack::write_due(bool final) {
    if (!mux_) return;
    MP4E_mux_t* mux = mux_->mux;
    if (gyro_) {
        std::vector<uint8_t> g;
        uint64_t start = 0;
        int dur = 0;
        while (gyro_->take(ticks_, final, g, start, dur))
            MP4E_put_sample_at(mux, gyro_id_, g.data(), int(g.size()), start, dur, MP4E_SAMPLE_RANDOM_ACCESS);
    }
    // The held snapshot once its 100 ms is over (or the file ends).
    if (held_reading_ && (final || ticks_ / rec::MetaJson::kMinGap > held_reading_t_ / rec::MetaJson::kMinGap)) apply_held_reading();
    if (meta_) {
        std::string j;
        uint64_t at = 0;
        if (meta_->take(final ? UINT64_MAX : ticks_, j, at, final && ticks_ ? ticks_ - 1 : UINT64_MAX))
            MP4E_put_sample_at(mux, meta_id_, j.data(), int(j.size()), at, 1, MP4E_SAMPLE_RANDOM_ACCESS);
    }
}

void CameraTrack::close() {
    if (!mux_) return;
    if (pictures_) {
        take_inbox();
        write_due(true);
    }
    held_reading_.reset();
    MP4E_close(mux_->mux);
    mp4_h26x_write_close(&mux_->video);
    mux_.reset();
    gyro_.reset();
    meta_.reset();
    gyro_id_ = meta_id_ = audio_id_ = -1;
}

int CameraTrack::write_audio(const uint8_t* p, size_t n, int duration) {
    if (!mux_ || audio_id_ < 0) return MP4E_STATUS_BAD_ARGUMENTS;
    return MP4E_put_sample(mux_->mux, audio_id_, p, int(n), duration, MP4E_SAMPLE_DEFAULT);
}

bool CameraTrack::write_sets() {
    if (!mux_) return false;
    const bool add = pictures_ > 0;
    const auto sets = params_.to_write(add);
    if (!add && !sets.empty()) {
        MP4E_clear_parameter_sets(mux_->mux, mux_->video.mux_track_id);
        const std::vector<uint8_t> sps = params_.latest_sps_nal();
        int sw = 0, sh = 0;
        if (hevc_ && !sps.empty() && MP4E_hevc_sps_size(sps.data(), int(sps.size()), &sw, &sh)) {
            MP4E_set_video_size(mux_->mux, mux_->video.mux_track_id, sw, sh);
            // A 4:3 picture recorded with the screen's black sides: 16:9 as a whole.
            const bool wide = hal::has_black_sides(unsigned(sw), unsigned(sh));
            MP4E_set_display_size(mux_->mux, mux_->video.mux_track_id, wide ? (sh * 16 / 9 + 1) & ~1 : 0, wide ? sh : 0);
        }
    }
    bool ok = true;
    for (const auto& p : sets)
        if (refused(mp4_h26x_write_nal(&mux_->video, p.data(), int(p.size()), nominal_))) ok = false;
    params_.written();
    return ok;
}

int CameraTrack::write_picture(const uint8_t* p, size_t n, int d, uint64_t mono_us) {
    if (!mux_) return MP4E_STATUS_BAD_ARGUMENTS;
    // The air unit's IMU leaves the picture for the GPMF track (the format's
    // track 2); a recording without the data tracks keeps it as it came.
    std::vector<rec::ImuMsg> imu;
    // At the end, as this receiver's own recordings append it: cut off, no
    // copy. Anywhere else (a stream recorded as it came): the whole picture
    // looked through and copied without it.
    if (gyro_ && hevc_ && !rec::strip_trailing_imu_sei(p, n, imu) && rec::strip_imu_sei(p, n, strip_buf_, imu)) {
        p = strip_buf_.data();
        n = strip_buf_.size();
    }
    const int rc = mp4_h26x_write_nal(&mux_->video, p, int(n), d);
    if (rc != MP4E_STATUS_OK) return rc;
    ++pictures_;
    if (!inbox_) return rc;
    if (gyro_ && !imu.empty()) gyro_->add(imu, ticks_);
    if (mono_us) { last_mono_ = mono_us; last_mono_ticks_ = ticks_; }
    ticks_ += uint64_t(d > 0 ? d : nominal_);
    take_inbox();
    write_due(false);
    return rc;
}

int CameraTrack::write_header(const uint8_t* p, size_t n) {
    if (!mux_) return MP4E_STATUS_BAD_ARGUMENTS;
    return mp4_h26x_write_nal(&mux_->video, p, int(n), nominal_);
}

int CameraTrack::duration(uint64_t from_us, uint64_t to_us) const {
    int d = nominal_;
    if (from_us && to_us > from_us) {
        const int measured = int(std::clamp<uint64_t>(to_us - from_us, 1000, 1000000) * 90000 / 1000000);
        if (std::abs(measured - nominal_) > nominal_ / 4) d = measured;
    }
    return d;
}

void CameraTrack::stream_size(int& w, int& h) const {
    if (!hevc_) return;
    const std::vector<uint8_t> sps = params_.latest_sps_nal();
    int sw = 0, sh = 0;
    if (!sps.empty() && MP4E_hevc_sps_size(sps.data(), int(sps.size()), &sw, &sh)) { w = sw; h = sh; }
}

}  // namespace dvr
