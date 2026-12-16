#include "dvr/camera_track.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "dvr/writer.hpp"
#include "third_party/minimp4.h"

namespace dvr {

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
    MP4E_set_full_frame_rate(m->mux);
    if (!comment.empty()) MP4E_set_text_comment(m->mux, comment.c_str());
    if (mp4_h26x_write_init(&m->video, m->mux, w, h, hevc_) != MP4E_STATUS_OK) {
        MP4E_close(m->mux);
        return false;
    }
    mux_ = std::move(m);
    return true;
}

void CameraTrack::close() {
    if (!mux_) return;
    MP4E_close(mux_->mux);
    mp4_h26x_write_close(&mux_->video);
    mux_.reset();
}

bool CameraTrack::write_sets() {
    if (!mux_) return false;
    const bool add = pictures_ > 0;
    const auto sets = params_.to_write(add);
    if (!add && !sets.empty()) {
        MP4E_clear_parameter_sets(mux_->mux, mux_->video.mux_track_id);
        const std::vector<uint8_t> sps = params_.latest_sps_nal();
        int sw = 0, sh = 0;
        if (hevc_ && !sps.empty() && MP4E_hevc_sps_size(sps.data(), int(sps.size()), &sw, &sh))
            MP4E_set_video_size(mux_->mux, mux_->video.mux_track_id, sw, sh);
    }
    bool ok = true;
    for (const auto& p : sets)
        if (refused(mp4_h26x_write_nal(&mux_->video, p.data(), int(p.size()), nominal_))) ok = false;
    params_.written();
    return ok;
}

int CameraTrack::write_picture(const uint8_t* p, size_t n, int d) {
    if (!mux_) return MP4E_STATUS_BAD_ARGUMENTS;
    const int rc = mp4_h26x_write_nal(&mux_->video, p, int(n), d);
    if (rc == MP4E_STATUS_OK) ++pictures_;
    return rc;
}

int CameraTrack::add_audio_track(int timescale, int channels, const uint8_t* dsi, int dsi_bytes,
                                 int default_duration) {
    if (!mux_) return -1;
    MP4E_track_t at{};
    at.object_type_indication = 0x40;   // AAC
    std::memcpy(at.language, "und", 4);
    at.track_media_kind = e_audio;
    at.time_scale = timescale;
    at.default_duration = default_duration;
    at.u.a.channelcount = channels;
    const int track = MP4E_add_track(mux_->mux, &at);
    if (track >= 0 && dsi && dsi_bytes > 0) MP4E_set_dsi(mux_->mux, track, dsi, dsi_bytes);
    return track;
}

int CameraTrack::write_audio(int track, const uint8_t* p, size_t n, int duration) {
    if (!mux_ || track < 0) return MP4E_STATUS_BAD_ARGUMENTS;
    return MP4E_put_sample(mux_->mux, track, p, int(n), duration, MP4E_SAMPLE_DEFAULT);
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
