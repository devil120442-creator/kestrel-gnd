// DVR audio: G.726 decode vectors, the AAC encoder, a unified
// recording with its audio track, the empty-audio-track cases, and
// fragmented recovery with all five tracks. The AAC parts need
// vo-aacenc (dvr/aac_encoder.hpp); without it the recording has no
// audio track and those checks say so and pass over.
#include "dvr/aac_encoder.hpp"
#include "dvr/dvr_recover.hpp"
#include "dvr/g726.hpp"
#include "dvr/stream_recorder.hpp"
#include "recording_fixture.hpp"
#include "dvr/mp4_api.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <unistd.h>
namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template <class F> void wait(F f) {
    for (int i = 0; i < 2000; ++i) { if (f()) return; std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    throw std::runtime_error("Recorder timeout");
}
// Pack 3-bit codes LSB-first, as AV_CODEC_ID_ADPCM_G726LE carries
// them (the stock ground decoder's codec id for fmt 3; MSB-first
// produces noise on hardware).
std::vector<uint8_t> pack(const std::vector<int>& codes) {
    std::vector<uint8_t> out((codes.size() * 3 + 7) / 8, 0);
    size_t bit = 0;
    for (int c : codes) {
        for (int k = 0; k < 3; ++k, ++bit)
            if (c >> k & 1) out[bit / 8] |= 1u << (bit % 8);
    }
    return out;
}
struct Tracks { int count = 0; unsigned audio_samples = 0, audio_scale = 0, audio_ch = 0;
                unsigned video_samples = 0, meta_samples = 0, audio_last_dur = 0;
                uint8_t dsi[2] = {}; };
Tracks demux(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    check(f, "file exists");
    fseek(f, 0, SEEK_END);
    const auto size = ftell(f);
    MP4D_demux_t m{};
    check(MP4D_open(&m, [](int64_t off, void* buf, size_t n, void* ctx) -> int {
              FILE* f = static_cast<FILE*>(ctx);
              return fseek(f, off, SEEK_SET) || fread(buf, 1, n, f) != n;
          }, f, size), "file demuxes");
    Tracks t;
    t.count = m.track_count;
    for (unsigned i = 0; i < m.track_count; ++i) {
        const auto& tr = m.track[i];
        if (tr.object_type_indication == 0x40) {
            t.audio_samples = tr.sample_count;
            t.audio_scale = tr.timescale;
            t.audio_ch = tr.SampleDescription.audio.channelcount;
            if (tr.dsi_bytes >= 2) { t.dsi[0] = tr.dsi[0]; t.dsi[1] = tr.dsi[1]; }
            if (tr.sample_count) {
                unsigned bytes = 0, ts = 0;
                MP4D_frame_offset(&m, i, tr.sample_count - 1, &bytes, &ts, &t.audio_last_dur);
            }
        } else if (tr.handler_type == 0x6d657461) t.meta_samples += tr.sample_count;   // 'meta'
        else t.video_samples = tr.sample_count;
    }
    MP4D_close(&m);
    fclose(f);
    return t;
}
std::vector<uint8_t> audio_packet(uint32_t pts_ms, int seq) {
    // Stock packet: type 6, 0x10, fmt 3 (G.726), seq, pts_ms, payload.
    std::vector<int> codes(512);
    for (int i = 0; i < 512; ++i) codes[i] = (i / 8) % 2 ? 3 : 4;   // a rough tone
    const auto payload = pack(codes);
    std::vector<uint8_t> p = {6, 0x10, 3, uint8_t(seq & 0x3f),
                              uint8_t(pts_ms), uint8_t(pts_ms >> 8),
                              uint8_t(pts_ms >> 16), uint8_t(pts_ms >> 24)};
    p.insert(p.end(), payload.begin(), payload.end());
    return p;
}
}  // namespace
int main() {
    try {
        // G.726: constant code 3 from reset. The first samples are the
        // ITU-T G.726 section 4 equations worked by hand (regression
        // vector; ffmpeg's decoder is not bit-exact with the standard,
        // measured SNR against it is the same as its own).
        {
            dvr::G726Decoder24k dec;
            const auto bytes = pack(std::vector<int>(64, 3));
            int16_t pcm[64];
            check(dec.decode(bytes.data(), bytes.size(), pcm) == 64, "G.726 sample count");
            check(pcm[0] == 60 && pcm[1] == 72 && pcm[2] == 80 && pcm[3] == 92,
                  "G.726 reset vector");
            // G726LE byte order, pinned to an ffmpeg adpcm_g726le
            // 24 kbit/s vector: its first byte 0xdf carries codes
            // 7,3,3 LSB-first (MSB-first would read 6,7,6 and the
            // decoded tone collapses to noise, SNR -20 dB measured).
            {
                const uint8_t le_byte = 0xdf;
                dvr::G726Decoder24k le, ref;
                int16_t got[2], want[2];
                check(le.decode(&le_byte, 1, got) == 2, "G726LE sample count");
                want[0] = ref.decode_code(7);
                want[1] = ref.decode_code(3);
                check(got[0] == want[0] && got[1] == want[1],
                      "G726LE LSB-first code order");
            }
            dvr::G726Decoder24k quiet;
            const auto silence = pack(std::vector<int>(512, 7));
            int16_t spcm[512];
            quiet.decode(silence.data(), silence.size(), spcm);
            int peak = 0;
            for (int16_t s : spcm) peak = std::max(peak, std::abs(int(s)));
            check(peak < 200, "G.726 silence code stays near zero");
        }
        // AAC encoder: one frame in, one raw frame out.
        const bool have_aac = dvr::AacEncoder().ok();
        if (!have_aac)
            printf("audio_record_test: no vo-aacenc in this build - AAC checks skipped\n");
        if (have_aac) {
            dvr::AacEncoder enc;
            check(enc.ok(), "AAC encoder init");
            int16_t pcm[dvr::AacEncoder::kFrameSamples];
            for (int i = 0; i < dvr::AacEncoder::kFrameSamples; ++i)
                pcm[i] = int16_t(12000 * std::sin(2 * M_PI * 440 * i / 8000.0));
            std::vector<uint8_t> frame;
            check(enc.encode(pcm, frame) && frame.size() > 100 && frame.size() < 1024,
                  "AAC frame encoded");
        }

        char dir[] = "audio-record-test-XXXXXX";
        check(mkdtemp(dir), "Create recording test folder");
        std::string dual;
        {
            dvr::StreamRecorder rec(dir, VideoCodec::H265, 64, 64, 60);
            rec.set_parameter_sets(recording_ps);
            // Switch on, audio packets aligned to the video clock
            // (first picture at 1000 ms, packets from 1000 ms).
            rec.set_audio_enabled(true);
            rec.toggle();
            wait([&] { return rec.state().recording; });
            for (int k = 0; k < 10; ++k) {
                const auto p = audio_packet(1000 + k * 64, k);
                rec.feed_audio(p.data(), p.size(), 3);
            }
            for (size_t i = 0; i < recording_frames.size(); ++i)
                rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),
                         1000000 + i * 16667);
            wait([&] { return rec.state().frames == recording_frames.size(); });
            dual = rec.state().file;
            rec.stop();
            wait([&] { const auto s = rec.state(); return !s.recording && !s.finishing; });
            check(rec.state().error.empty(), "dual-track recording has no error");
            const Tracks t = demux(dual);
            check(t.video_samples == 8, "unified file keeps the video");
            check(t.meta_samples >= 1, "unified file keeps its JSON metadata track");
            if (have_aac) {
                // video, JSON metadata, audio (the GPMF track, empty
                // without an IMU, is dropped at finalize)
                check(t.count == 3, "unified file: video, metadata and audio tracks");
                check(t.audio_samples >= 4 && t.audio_scale == 8000 && t.audio_ch == 1,
                      "audio track: AAC samples at 8 kHz mono");
                check(t.dsi[0] == 0x15 && t.dsi[1] == 0x88, "audio DSI is AAC-LC 8 kHz mono");
            } else
                check(t.count == 2, "no vo-aacenc: no audio track");
            // Switch on but no packets: the finalized file has no
            // audio track, as if the switch were off.
            rec.toggle();
            wait([&] { return rec.state().recording; });
            for (size_t i = 0; i < recording_frames.size(); ++i)
                rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),
                         2000000 + i * 16667);
            wait([&] { return rec.state().frames == recording_frames.size(); });
            const std::string silent = rec.state().file;
            rec.stop();
            wait([&] { const auto s = rec.state(); return !s.recording && !s.finishing; });
            const Tracks s = demux(silent);
            check(s.count == 2 && s.video_samples == 8 && s.audio_samples == 0,
                  "no audio packets: empty track dropped at finalize");
            // Switch off: packets are not taken, file unchanged.
            rec.set_audio_enabled(false);
            rec.toggle();
            wait([&] { return rec.state().recording; });
            const auto p = audio_packet(3000, 0);
            rec.feed_audio(p.data(), p.size(), 2);
            for (size_t i = 0; i < recording_frames.size(); ++i)
                rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),
                         3000000 + i * 16667);
            wait([&] { return rec.state().frames == recording_frames.size(); });
            const std::string off = rec.state().file;
            rec.stop();
            wait([&] { const auto s = rec.state(); return !s.recording && !s.finishing; });
            check(demux(off).count == 2, "switch off: no audio track");
        }
        // Fragmented unified file (power cut): recovery finalizes
        // every track - video, GPMF, overlay, JSON metadata, audio -
        // and an empty audio track is dropped there too. The audio
        // samples stop well before the video ends: recovery must not
        // stretch the last AAC frame to the video's end.
        for (int with_audio = 0; with_audio < 2; ++with_audio) {
            const std::string path = std::string(dir) + (with_audio ? "/frag-dual.mp4" : "/frag-empty.mp4");
            FILE* f = fopen(path.c_str(), "wb");
            check(f, "fragmented file");
            MP4E_mux_t* mux = MP4E_open(0, 1, f, [](int64_t off, const void* p, size_t n, void* t) {
                FILE* f = static_cast<FILE*>(t);
                return int(fseeko(f, off, SEEK_SET) || fwrite(p, 1, n, f) != n);
            });
            MP4E_set_finalize(mux);
            mp4_h26x_writer_t video{};
            check(mp4_h26x_write_init(&video, mux, 64, 64, 1) == MP4E_STATUS_OK, "video track");
            MP4E_track_t at{};
            at.object_type_indication = 0x40;
            memcpy(at.language, "und", 4);
            at.track_media_kind = e_audio;
            at.time_scale = 16000;
            at.default_duration = 1024;
            at.u.a.channelcount = 1;
            const int gtr = MP4E_add_meta_track(mux, 90000, "gpmd", nullptr, "fpvOS GPMF");
            const int otr = MP4E_add_meta_track(mux, 90000, "mett",
                                                "application/vnd.fpvos.overlay", "fpvOS overlay");
            const int mtr = MP4E_add_meta_track(mux, 90000, "mett",
                                                "application/vnd.fpvos.meta+json", "fpvOS meta");
            const int atr = MP4E_add_track(mux, &at);
            MP4E_set_dsi(mux, atr, dvr::AacEncoder::kDsi, 2);
            for (const auto& ps : recording_ps)
                mp4_h26x_write_nal(&video, ps.data(), int(ps.size()), 1500);
            std::vector<uint8_t> adata(200, 0x11);
            const char meta[] = "{\"format\":\"fpvos.recording\"}";
            MP4E_put_sample_at(mux, mtr, meta, sizeof meta - 1, 0, 9000,
                               MP4E_SAMPLE_RANDOM_ACCESS);
            MP4E_put_sample_at(mux, otr, adata.data(), 16, 0, 90000,
                               MP4E_SAMPLE_RANDOM_ACCESS);
            MP4E_put_sample_at(mux, gtr, adata.data(), 16, 0, 90000,
                               MP4E_SAMPLE_RANDOM_ACCESS);
            for (size_t i = 0; i < recording_frames.size(); ++i) {
                mp4_h26x_write_nal(&video, recording_frames[i].data(),
                                   int(recording_frames[i].size()), 1500);
                if (with_audio && i < 2)   // 2 AAC frames, then the mic stops
                    MP4E_put_sample(mux, atr, adata.data(), int(adata.size()), 1024,
                                    MP4E_SAMPLE_DEFAULT);
            }
            MP4E_flush(mux);   // power cut: no close, no finalize
            fclose(f);
            check(dvr_finalize_fragmented(path), "fragmented file recovered");
            const Tracks t = demux(path);
            check(t.video_samples == 8, "recovery keeps the video");
            if (with_audio) {
                check(t.count == 5 && t.audio_samples == 2,
                      "recovery keeps all five tracks");
                check(t.audio_last_dur == 1024,
                      "recovery does not stretch the last AAC frame to the video's end");
            } else
                check(t.count == 4, "recovery drops the empty audio track");
        }
        printf("audio_record_test: ok\n");
        return 0;
    } catch (const std::exception& e) {
        printf("audio_record_test: FAIL %s\n", e.what());
        return 1;
    }
}
