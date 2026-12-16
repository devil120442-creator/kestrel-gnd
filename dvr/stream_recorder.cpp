#include "stream_recorder.hpp"
#include "aac_encoder.hpp"
#include "camera_track.hpp"
#include "g726.hpp"
#include "dvr_recover.hpp"
#include "dvr_library.hpp"
#include "param_sets.hpp"
#include "writer.hpp"
#include "recording_name.hpp"
#include "third_party/minimp4.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <fcntl.h>
#include <pthread.h>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace dvr {
StreamRecorder::StreamRecorder(std::string dir,VideoCodec codec,int width,int height,int fps)
    :directory_(std::move(dir)),codec_(codec),width_(width),height_(height),fps_(std::max(1,fps)),worker_([this]{run();}) {
    // Recordings a power cut or a crash left fragmented (the file is made
    // plain only when REC stops), made playable: once, at start, on a thread
    // of its own at the lowest priority - a long one takes a while to read.
    // It only reads the name of the one being recorded, kept apart from the
    // recorder so that the thread may outlive it.
    struct stat st{};
    if(directory_.empty() || stat(directory_.c_str(),&st) || !S_ISDIR(st.st_mode)) return;
    std::thread([dir=directory_,active=active_] {
        pthread_setname_np(pthread_self(),"dvr-recover");
        setpriority(PRIO_PROCESS,0,19);   // this thread only, on Linux
        dvr_recover_recordings(dir,[active] {std::lock_guard<std::mutex> lock(active->mutex);return active->name;});
    }).detach();
}
StreamRecorder::~StreamRecorder() {
    stop();
    {std::lock_guard<std::mutex> lock(mutex_);shutdown_=true;}
    wake_.notify_one(); worker_.join();
}
StreamRecorder::State StreamRecorder::state() const {std::lock_guard<std::mutex> lock(mutex_);auto s=state_;s.telemetry_error=telemetry_.error();if(!s.recording && telemetry_.pending())s.finishing=true;return s;}
void StreamRecorder::set_telemetry(std::shared_ptr<const media::TelemetrySample> sample) {
    std::lock_guard<std::mutex> lock(mutex_);latest_telemetry_=std::move(sample);
}
void StreamRecorder::toggle() {
    std::lock_guard<std::mutex> lock(mutex_);
    if(requested_) {requested_=false; Item item;item.kind=Item::Stop;queue_.push_back(std::move(item));}
    else {
        ++session_; requested_=true;latest_telemetry_=std::make_shared<media::TelemetrySample>();
        Item item; item.kind=Item::Start;queue_.push_back(std::move(item));
    }
    wake_.notify_one();
}
void StreamRecorder::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    if(requested_.exchange(false)) {Item item;item.kind=Item::Stop;queue_.push_back(std::move(item));wake_.notify_one();}
}
void StreamRecorder::enqueue(Item item) {
    std::lock_guard<std::mutex> lock(mutex_);
    if(shutdown_ || (item.kind==Item::Frame && !requested_)) return;
    if(item.kind==Item::Audio && queued_audio_>=300) {++audio_dropped_;return;}
    if(item.kind==Item::Frame && (queued_frames_>=60 || queued_+item.size()>(4u<<20))) {
        ++state_.dropped;
        // Do not silently produce a recording with an unbounded gap.
        state_.error="Recording storage cannot keep up";
        requested_=false; Item stop;stop.kind=Item::Stop;queue_.push_back(std::move(stop));wake_.notify_one();return;
    }
    if(item.kind==Item::Frame)item.telemetry=latest_telemetry_;
    if(item.kind==Item::Frame)++queued_frames_;
    if(item.kind==Item::Audio)++queued_audio_;
    queued_+=item.size();queue_.push_back(std::move(item));wake_.notify_one();
}
void StreamRecorder::set_parameter_sets(const std::vector<std::vector<uint8_t>>& ps) {Item i;i.kind=Item::Params;i.params=ps;enqueue(std::move(i));}
void StreamRecorder::feed(std::shared_ptr<std::vector<uint8_t>> data,uint64_t us) {Item i;i.data=std::move(data);i.us=us;enqueue(std::move(i));}
void StreamRecorder::feed(const bus::PictureRef& p,uint64_t us) {
    if(p->pool->free_count()<kRecordingPoolReserve) {feed(std::make_shared<std::vector<uint8_t>>(p->data(),p->data()+p->len),us);return;}
    Item i;i.picture=p;i.us=us;enqueue(std::move(i));
}
void StreamRecorder::feed_audio(const uint8_t* data,size_t len,int port) {
    if(!requested_ || !audio_session_) return;
    // Stock audio packet: [0]type [1]=0x10 [2]fmt [3]chn/seq
    // [4..7]pts_ms LE [8..]payload. Anything else is not audio we know.
    if(len<8 || data[1]!=0x10) {
        static std::atomic<int> bad{0};
        if(++bad<=3) printf("DVR: audio packet not stock format (port%d len=%zu head=%02x %02x)\n",
                            port,len,len?data[0]:0,len>1?data[1]:0);
        return;
    }
    Item i;i.kind=Item::Audio;i.port=port;i.fmt=data[2];i.seq=data[3]&0x3f;
    i.pts_ms=uint32_t(data[4])|uint32_t(data[5])<<8|uint32_t(data[6])<<16|uint32_t(data[7])<<24;
    i.data=std::make_shared<std::vector<uint8_t>>(data+8,data+len);
    enqueue(std::move(i));
}
void StreamRecorder::run() {
    int fd=-1;
    std::unique_ptr<DvrWriter> writer;
    // The file's muxer, its parameter sets and the duration rule
    // (camera_track.hpp, as the VRX Pro's recorder writes it): a set changed
    // under the file's pictures (a new camera mode) closes it, and the
    // recording goes on in a new one (gehee/fpvOS#35).
    CameraTrack track(codec_==VideoCodec::H265,fps_);
    auto& params=track.params();
    // frames: the recording's pictures (state_.frames), across its files;
    // file_frames: the open file's.
    uint64_t frames=0,file_frames=0,ticks=0;
    std::string file;
    // A picture is written once the next is in: its duration is the time to
    // the next, not since the one before (DVR::run_dvr's rule). After a gap
    // the picture past it came early and then stood - a jump, then a freeze,
    // where the screen had frozen on the one before it.
    Item held;
    bool have_held=false;
    // DVR audio (CX10 r42/r57/r58): stock air units send AAC-LC 8 kHz
    // mono (fmt 2), passed through unchanged into an 8 kHz track;
    // G.726LE 24 kbit/s (fmt 3, the stock ground decoder's
    // AV_CODEC_ID_ADPCM_G726LE at 8000 Hz -- r58 fixes the LSB-first
    // unpacking; MSB-first through r57 was noise on hardware) is
    // decoded and encoded at 8 kHz into the same track
    // (aac_encoder.hpp says why 8 kHz). First packet fixes the mode
    // for the file; the other fmt is counted and dropped. The track
    // is added when the file opens if the menu switch
    // was on at REC start; with no packets the finalized file drops the
    // empty track (minimp4 plain index), and a power-cut fMP4 carries an
    // empty audio track, which players accept.
    struct Audio {
        bool session=false; int track=-1;
        std::unique_ptr<AacEncoder> enc;
        G726Decoder24k g726;
        bool aligned=false,have_pts0=false,have_video_t0=false,offset_known=false;
        int64_t pts0_ms=0,offset_ms=0,next_pts_us=-1;
        uint64_t video_t0_us=0;
        std::deque<int16_t> pre;          // 8 kHz PCM before alignment
        std::vector<int16_t> pcm16;       // 8 kHz PCM awaiting AAC frames
        int fmt_mode=0;                   // 0 unknown, else 2 or 3
        std::deque<std::vector<uint8_t>> pre_frames;     // fmt2, pre-align
        std::deque<std::vector<uint8_t>> pending_frames; // fmt2, pre-fragment
        std::vector<uint8_t> silent_frame;               // encoded silence
        uint64_t port_pkts[4]={},fmt2=0,fmt3=0,fmt_other=0,aac_frames=0,gap_ms=0;
        void reset_file() {
            track=-1;enc.reset();g726.reset();
            aligned=have_pts0=have_video_t0=offset_known=false;
            pts0_ms=offset_ms=0;next_pts_us=-1;video_t0_us=0;
            pre.clear();pcm16.clear();fmt_mode=0;
            pre_frames.clear();pending_frames.clear();silent_frame.clear();
        }
    } audio;
    auto audio_push8=[&](int16_t s) { audio.pcm16.push_back(s); };
    auto audio_silence_ms=[&](int64_t ms) {for(int64_t i=0;i<ms*8;i++)audio_push8(0);};
    std::vector<uint8_t> aac_frame;
    auto audio_encode=[&](bool flush) {
        if(!track.is_open() || audio.track<0 || !audio.enc) {audio.pcm16.clear();return;}
        // Not before the first picture fragment: the moov written with
        // the first fragment takes its duration from the video track.
        if(!ticks && !flush) return;
        while(audio.pcm16.size()>=size_t(AacEncoder::kFrameSamples) || (flush && !audio.pcm16.empty())) {
            int16_t frame[AacEncoder::kFrameSamples]={};
            const size_t n=std::min(audio.pcm16.size(),size_t(AacEncoder::kFrameSamples));
            std::copy(audio.pcm16.begin(),audio.pcm16.begin()+n,frame);
            audio.pcm16.erase(audio.pcm16.begin(),audio.pcm16.begin()+n);
            if(!audio.enc->encode(frame,aac_frame)) {printf("DVR: AAC encode failed, audio frame dropped\n");continue;}
            const int rc=track.write_audio(audio.track,aac_frame.data(),aac_frame.size(),
                                         AacEncoder::kFrameSamples);
            if(rc!=MP4E_STATUS_OK) throw std::runtime_error("Recording audio write failed");
            ++audio.aac_frames;
        }
    };
    // One fmt2 AAC frame into the track (1024 samples at 8 kHz).
    // Before the first picture fragment frames queue, as encoded
    // audio does, so the moov duration comes from the video track.
    std::function<void(const std::vector<uint8_t>&,bool)> audio_put_frame =
    [&](const std::vector<uint8_t>& frame,bool flush) {
        if(!track.is_open() || audio.track<0 || frame.empty()) return;
        if(!ticks && !flush) {audio.pending_frames.push_back(frame);return;}
        while(!audio.pending_frames.empty()) {
            const auto f=std::move(audio.pending_frames.front());
            audio.pending_frames.pop_front();
            if(track.write_audio(audio.track,f.data(),f.size(),
                               AacEncoder::kFrameSamples)!=MP4E_STATUS_OK)
                throw std::runtime_error("Recording audio write failed");
            ++audio.aac_frames;
        }
        if(track.write_audio(audio.track,frame.data(),frame.size(),
                           AacEncoder::kFrameSamples)!=MP4E_STATUS_OK)
            throw std::runtime_error("Recording audio write failed");
        ++audio.aac_frames;
    };
    auto audio_silent_frames=[&](int64_t frames,bool aligned) {
        if(audio.silent_frame.empty()) return;
        for(int64_t i=0;i<frames;i++) {
            if(aligned) audio_put_frame(audio.silent_frame,false);
            else audio.pre_frames.push_back(audio.silent_frame);
        }
    };
    // Align the buffered audio to the video timeline once both the first
    // packet's pts and the first picture's capture stamp are known.
    // elapsed_ms: how far into the file the video already is, for the
    // fallback when the two clocks plainly do not agree.
    auto audio_align=[&](int64_t elapsed_ms) {
        if(audio.aligned || !audio.have_pts0 || !audio.have_video_t0) return;
        audio.aligned=true;
        const int64_t offset=audio.pts0_ms-int64_t(audio.video_t0_us/1000);
        audio.offset_ms=offset;audio.offset_known=true;
        if(audio.fmt_mode==2) {
            // Whole 128 ms frames: pad silence or drop head frames.
            if(offset>2000 || offset<-2000) {
                printf("DVR: audio pts offset %lld ms implausible (clocks unrelated?) - aligning to arrival\n",
                       (long long)offset);
                audio_silent_frames(std::min<int64_t>(elapsed_ms,2000)/128,true);
            } else if(offset>64) {
                printf("DVR: audio starts %lld ms after video - silence padded\n",(long long)offset);
                audio_silent_frames((offset+64)/128,true);
            } else if(offset<-64) {
                printf("DVR: audio starts %lld ms before video - head trimmed\n",(long long)-offset);
                size_t drop=std::min(audio.pre_frames.size(),size_t((-offset+64)/128));
                audio.pre_frames.erase(audio.pre_frames.begin(),audio.pre_frames.begin()+drop);
            } else printf("DVR: audio aligned with video (offset %lld ms)\n",(long long)offset);
            for(const auto& f:audio.pre_frames) audio_put_frame(f,false);
            audio.pre_frames.clear();
            return;
        }
        if(offset>2000 || offset<-2000) {
            printf("DVR: audio pts offset %lld ms implausible (clocks unrelated?) - aligning to arrival\n",
                   (long long)offset);
            audio_silence_ms(std::min<int64_t>(elapsed_ms,2000));
        } else if(offset>0) {
            printf("DVR: audio starts %lld ms after video - silence padded\n",(long long)offset);
            audio_silence_ms(offset);
        } else if(offset<0) {
            printf("DVR: audio starts %lld ms before video - head trimmed\n",(long long)-offset);
            size_t drop=std::min(audio.pre.size(),size_t(-offset*8));
            audio.pre.erase(audio.pre.begin(),audio.pre.begin()+drop);
        } else printf("DVR: audio aligned with video (offset 0 ms)\n");
        for(int16_t s:audio.pre)audio_push8(s);
        audio.pre.clear();
        audio_encode(false);
    };
    // Ready: 64 MiB free, or that much to be had from the oldest finished
    // recordings, which REC start and the writer clear (purge_oldest_recordings)
    // as the VRX Pro does - a full card of old clips must not refuse REC.
    auto storage=[&] {
        struct statvfs space{};
        const bool ok=!directory_.empty() && !statvfs(directory_.c_str(),&space);
        const uint64_t free_bytes=ok?uint64_t(space.f_bavail)*space.f_frsize:0;
        const std::string active=file.empty()?std::string():file.substr(file.find_last_of('/')+1);
        const bool ready=ok && (free_bytes>=(64u<<20) ||
            free_bytes+reclaimable_recording_bytes(directory_,active)>=(64u<<20));
        std::lock_guard<std::mutex> lock(mutex_);
        state_.free_bytes=free_bytes;
        state_.storage_ready=ready;
    };
    storage();
    auto storage_time=std::chrono::steady_clock::now();
    // The held picture out, lasting until next_us (0: unknown, nominal).
    // Its telemetry at its own start. It counted as recorded once taken
    // (state_.frames); one the muxer refuses counts as dropped instead.
    auto put_held=[&](uint64_t next_us) {
        if(!have_held) return;
        have_held=false;
        const Item h=std::move(held);
        held=Item();
        const int d=track.duration(h.us,next_us);
        const int rc=track.write_picture(h.bytes(),h.size(),d);
        if(rc!=MP4E_STATUS_OK && rc!=MP4E_STATUS_BAD_ARGUMENTS) throw std::runtime_error("Recording write failed");
        if(rc==MP4E_STATUS_OK){telemetry_.append(ticks*1000000/90000,h.telemetry);ticks+=d;}
        else {--file_frames;std::lock_guard<std::mutex> lock(mutex_);state_.frames=--frames;++state_.dropped;}
    };
    auto set_active=[&](const std::string& path) {
        std::lock_guard<std::mutex> lock(active_->mutex);
        active_->name=path.empty()?std::string():path.substr(path.find_last_of('/')+1);
    };
    // The size the stream's SPS gives (HEVC), else the one configured.
    auto stream_size=[&](int& w,int& h) {w=width_;h=height_;track.stream_size(w,h);};
    // The open file finished: its last picture, the muxer (made plain), the
    // writer and the descriptor. A file with no picture goes; one the card
    // stopped taking stays fragmented - the muxer could not make it plain -
    // and is finalized from what reached the card, so it plays in the
    // gallery now, not only after the next start's recovery. false: the
    // card failed it.
    auto finish_file=[&] {
        // The last picture first, nominal: there is no next.
        if(track.is_open()) {try{put_held(0);}catch(const std::exception&){}}
        have_held=false;held=Item();
        // The audio tail: unaligned buffered PCM goes in as-is (no video
        // stamp ever arrived), then the partial AAC frame zero-padded.
        if(track.is_open() && audio.track>=0) {
            try{
                if(!audio.aligned && audio.have_pts0) {
                    printf("DVR: audio never aligned (no video stamp) - buffered audio kept\n");
                    for(int16_t s:audio.pre)audio_push8(s);
                    audio.pre.clear();audio.aligned=true;
                }
                if(!audio.aligned && audio.fmt_mode==2 && !audio.pre_frames.empty()) {
                    printf("DVR: audio never aligned (no video stamp) - buffered audio kept\n");
                    for(const auto& f:audio.pre_frames) audio_put_frame(f,true);
                    audio.pre_frames.clear();audio.aligned=true;
                }
                audio_encode(true);
                if(!audio.pending_frames.empty()) {
                    const auto f=audio.pending_frames.front();
                    audio.pending_frames.pop_front();
                    audio_put_frame(f,true);
                }
            }catch(const std::exception&){}
        }
        if(fd>=0)telemetry_.finish();
        track.close();
        bool ok=true;
        if(writer && !writer->finish()) {
            ok=false;
            std::lock_guard<std::mutex> lock(mutex_);state_.error="Recording storage write failed";
        }
        writer.reset();
        if(fd>=0) {::close(fd);fd=-1;}
        if(!file_frames && !file.empty()) unlink(file.c_str());
        else if(!ok && !file.empty() && !dvr_finalize_fragmented(file))
            printf("DVR: %s left fragmented after the card failed - the next start recovers it\n",file.c_str());
        return ok;
    };
    auto close=[&] {
        set_active(std::string());
        {std::lock_guard<std::mutex> lock(mutex_);state_.recording=false;state_.finishing=fd>=0;}
        finish_file();
        if(audio.session) {
            printf("DVR: audio port2_pkts=%llu port3_pkts=%llu fmt2=%llu fmt3=%llu fmt_other=%llu "
                   "aac_frames=%llu gap_ms=%llu dropped=%llu offset_ms=%s\n",
                   (unsigned long long)audio.port_pkts[2],(unsigned long long)audio.port_pkts[3],
                   (unsigned long long)audio.fmt2,(unsigned long long)audio.fmt3,
                   (unsigned long long)audio.fmt_other,
                   (unsigned long long)audio.aac_frames,(unsigned long long)audio.gap_ms,
                   (unsigned long long)audio_dropped_.load(),
                   audio.offset_known?std::to_string(audio.offset_ms).c_str():"unknown");
            audio.session=false;audio_session_=false;
        }
        {std::lock_guard<std::mutex> lock(mutex_);state_.finishing=false;}
    };
    // The file brought up to the stream's parameter sets: all of them, in
    // place of any it had, while it has no picture (the track sized from the
    // SPS); else those it lacks.
    auto header=[&] {
        if(track.is_open() && !track.write_sets()) throw std::runtime_error("Recording parameter sets rejected");
    };
    // A new file for the recording, numbered (fpvOS_NNNN.mp4: the
    // gallery, the web view and the card's clean-up take them as
    // recordings), with a fresh muxer: its track takes no picture before a
    // keyframe, as at REC start. keep: a file just finished, which the
    // card's clean-up leaves.
    auto open_file=[&](const std::string& keep) {
        file_frames=0;ticks=0;file.clear();
        struct statvfs space{};
        if(directory_.empty()) throw std::runtime_error("No recording folder configured");
        // Room on the card first, from the oldest finished recordings.
        purge_oldest_recordings(directory_,kDvrMinFreeBytes,keep);
        if(statvfs(directory_.c_str(),&space)) throw std::runtime_error(std::string("Recording folder: ")+strerror(errno));
        if(uint64_t(space.f_bavail)*space.f_frsize<(64u<<20)) throw std::runtime_error("Less than 64 MiB recording space remains");
        // Numbered names (r77): fpvOS_NNNN.mp4, next past the highest
        // on the card -- not the wall clock, which may be unset or
        // repeat a second. O_EXCL still guards the create itself; a
        // name taken since the scan just takes the next number.
        for(int tries=0;tries<1000;++tries) {
            file=numbered_recording_path(directory_,".mp4");
            fd=open(file.c_str(),O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0644);
            if(fd>=0 || errno!=EEXIST) break;
        }
        if(fd<0) {file.clear();throw std::runtime_error(std::string("Create recording: ")+strerror(errno));}
        set_active(file);
        telemetry_.begin(file);
        // The writer keeps room on the card while it writes (never
        // this file) and says when the card stops taking it: the
        // recording ends then, with the reason shown.
        const std::string name=file.substr(file.find_last_of('/')+1);
        writer=std::make_unique<DvrWriter>(fd,directory_,name,[this](const char* why) {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.error=std::string("Recording stopped: ")+(std::strcmp(why,"CARD FULL")==0?"card full":"card error");
            if(requested_.exchange(false)) {Item stop;stop.kind=Item::Stop;queue_.push_back(std::move(stop));}
            wake_.notify_one();
        },8u<<20);
        if(!track.open(writer.get(),width_,height_,true)) throw std::runtime_error("Cannot open MP4 writer");
        // Audio track before the first fragment (the moov is written
        // then); reset_file also restarts the audio timeline for a
        // next_file. Encoder failure leaves a video-only file.
        audio.reset_file();
        if(audio.session) {
            // Track first: fmt2 passthrough needs no encoder. The
            // encoder serves fmt3 and makes the silent frame used to
            // pad fmt2 gaps/alignment.
            audio.track=track.add_audio_track(AacEncoder::kSampleRate,AacEncoder::kChannels,
                                              AacEncoder::kDsi,int(sizeof(AacEncoder::kDsi)),
                                              AacEncoder::kFrameSamples);
            if(audio.track>=0) {
                audio.enc=std::make_unique<AacEncoder>();
                if(audio.enc->ok()) {
                    int16_t zeros[AacEncoder::kFrameSamples]={};
                    std::vector<uint8_t> f;
                    if(audio.enc->encode(zeros,f) && audio.enc->encode(zeros,f))
                        audio.silent_frame=f;
                } else audio.enc.reset();
            }
            printf("DVR: audio track %s (AAC-LC %d Hz mono, fmt2 passthrough / fmt3 encode)\n",
                   audio.track>=0?"on":"unavailable, video only",AacEncoder::kSampleRate);
        }
        header();
        {std::lock_guard<std::mutex> lock(mutex_);state_.file=file;}
    };
    // The stream's parameter sets changed under the open file's pictures:
    // that file is finished as if REC had been pressed, and the recording
    // goes on in a new one with the new sets in its own hvcC. One decoder
    // configuration cannot hold both modes - their sets share ids. The
    // recording stays on throughout (state_.recording, the telemetry track
    // in step with each file); it ends only if the card fails either file.
    auto next_file=[&] {
        const std::string done=file;
        if(!finish_file()) throw std::runtime_error("Recording storage write failed");
        printf("DVR: %s done at %llu pictures - the stream's parameter sets changed\n",
               done.c_str(),(unsigned long long)file_frames);
        open_file(done.substr(done.find_last_of('/')+1));
        int w=0,h=0;stream_size(w,h);
        printf("DVR: recording -> %s (%dx%d)\n",file.c_str(),w,h);
    };
    for(;;) {
        Item item;
        {std::unique_lock<std::mutex> lock(mutex_);wake_.wait_for(lock,std::chrono::seconds(1),[&]{return shutdown_ || !queue_.empty();});
         // Idle, the card is asked only every 5 s (statvfs; the oldest
         // recordings listed only when it is nearly full).
         if(queue_.empty()) {
             if(shutdown_) break;
             lock.unlock();
             const auto now=std::chrono::steady_clock::now();
             if(track.is_open() || now-storage_time>=std::chrono::seconds(5)) {storage();storage_time=now;}
             continue;
         }
         item=std::move(queue_.front());queue_.pop_front();queued_-=item.size();
         if(item.kind==Item::Frame)--queued_frames_;
         if(item.kind==Item::Audio)--queued_audio_;}
        try {
            const auto now=std::chrono::steady_clock::now();
            if(now-storage_time>=std::chrono::seconds(1)) {
                storage();storage_time=now;
                if(track.is_open() && !state().storage_ready) throw std::runtime_error("Recording storage full or unavailable");
            }
            if(item.kind==Item::Stop) {close();continue;}
            if(item.kind==Item::Params) {
                // In the stream's order: the pictures queued before them are
                // the old sets', those after the new ones'.
                params.replace(item.params);
                if(!track.is_open()) continue;
                switch(params.before_picture(file_frames>0)) {
                case RecordingParamSets::Before::Nothing: break;   // the same sets again
                case RecordingParamSets::Before::Write: header(); break;
                case RecordingParamSets::Before::NewFile: next_file(); break;
                }
                continue;
            }
            if(item.kind==Item::Start) {
                close(); frames=0;
                audio=Audio();audio.session=audio_want_.load();audio_session_=audio.session;
                audio_dropped_=0;
                if(audio.session)printf("DVR: audio recording on (menu switch)\n");
                {std::lock_guard<std::mutex> lock(mutex_);state_.error.clear();state_.frames=state_.dropped=0;}
                open_file(std::string());
                {std::lock_guard<std::mutex> lock(mutex_);state_.recording=true;}
                continue;
            }
            if(item.kind==Item::Audio) {
                if(!track.is_open() || !audio.session) continue;
                if(item.port>=0 && item.port<4)++audio.port_pkts[item.port];
                if(item.fmt!=2 && item.fmt!=3) {
                    if(++audio.fmt_other==1 || audio.fmt_other%100==0)
                        printf("DVR: audio fmt=%d unknown, dropped (count %llu)\n",
                               item.fmt,(unsigned long long)audio.fmt_other);
                    continue;
                }
                if(!audio.fmt_mode) audio.fmt_mode=item.fmt;
                if(item.fmt!=audio.fmt_mode) {
                    if(++audio.fmt_other==1 || audio.fmt_other%100==0)
                        printf("DVR: audio fmt=%d but file mode is fmt%d, dropped (count %llu)\n",
                               item.fmt,audio.fmt_mode,(unsigned long long)audio.fmt_other);
                    continue;
                }
                if(item.fmt==2) {
                    // fmt 2: AAC-LC 8 kHz mono, one 1024-sample frame
                    // per packet (stock send path), raw or ADTS-wrapped
                    // -- which one is unconfirmed, so accept both and
                    // log the first packet head as the evidence.
                    ++audio.fmt2;
                    const auto& payload=*item.data;
                    if(!audio.have_pts0) {
                        audio.have_pts0=true;audio.pts0_ms=item.pts_ms;
                        printf("DVR: first audio packet port%d fmt=2 seq=%d pts_ms=%u payload=%zu head=",
                               item.port,item.seq,item.pts_ms,payload.size());
                        for(size_t i=0;i<payload.size() && i<16;i++) printf("%02x",payload[i]);
                        printf("\n");
                    }
                    std::vector<std::vector<uint8_t>> frames;
                    if(payload.size()>=7 && payload[0]==0xff && (payload[1]&0xf6)==0xf0) {
                        // ADTS: split frames, strip headers.
                        size_t off=0;
                        while(off+7<=payload.size() && payload[off]==0xff &&
                              (payload[off+1]&0xf6)==0xf0) {
                            const size_t flen=(size_t(payload[off+3]&3)<<11)|
                                              (size_t(payload[off+4])<<3)|(payload[off+5]>>5);
                            const size_t hdr=(payload[off+1]&1)?7:9;
                            if(flen<=hdr || off+flen>payload.size()) break;
                            frames.emplace_back(payload.begin()+off+hdr,
                                                payload.begin()+off+flen);
                            off+=flen;
                        }
                        if(frames.empty())
                            printf("DVR: audio fmt=2 ADTS parse failed len=%zu head=%02x%02x%02x%02x\n",
                                   payload.size(),payload[0],payload[1],payload[2],payload[3]);
                    } else if(!payload.empty()) {
                        frames.push_back(payload);   // raw AAC frame
                    }
                    if(frames.empty()) continue;
                    const int64_t pts_us=int64_t(item.pts_ms)*1000;
                    if(audio.next_pts_us>=0) {
                        const int64_t delta=pts_us-audio.next_pts_us;
                        if(delta>20000) {
                            const int64_t pad=std::min<int64_t>((delta+64000)/128000,8);
                            audio.gap_ms+=pad*128;
                            audio_silent_frames(pad,audio.aligned);
                            printf("DVR: audio gap %lld ms padded with silence\n",
                                   (long long)delta/1000);
                        } else if(delta<-1000000) {
                            printf("DVR: audio pts jumped back %lld ms - resync\n",
                                   (long long)-delta/1000);
                        }
                    }
                    audio.next_pts_us=pts_us+int64_t(frames.size())*128000;
                    if(audio.aligned) {
                        for(const auto& f:frames) audio_put_frame(f,false);
                    } else {
                        for(auto& f:frames) audio.pre_frames.push_back(std::move(f));
                        while(audio.pre_frames.size()>24) audio.pre_frames.pop_front();
                        audio_align(int64_t(ticks/90));
                    }
                    continue;
                }
                ++audio.fmt3;
                if(!audio.have_pts0) {
                    audio.have_pts0=true;audio.pts0_ms=item.pts_ms;
                    printf("DVR: first audio packet port%d fmt=3 seq=%d pts_ms=%u payload=%zu\n",
                           item.port,item.seq,item.pts_ms,item.data->size());
                }
                int16_t pcm[512];
                const size_t samples=audio.g726.decode(item.data->data(),
                    std::min(item.data->size(),size_t(192)),pcm);   // <=512 samples a packet
                // A pts jump past the samples just decoded is lost
                // packets: pad silence so the track stays in step.
                const int64_t pts_us=int64_t(item.pts_ms)*1000;
                if(audio.next_pts_us>=0) {
                    const int64_t delta=pts_us-audio.next_pts_us;
                    if(delta>20000) {
                        const int64_t pad=std::min<int64_t>(delta/1000,1000);
                        audio.gap_ms+=pad;
                        if(audio.aligned)audio_silence_ms(pad);
                        else for(int64_t i=0;i<pad*8;i++)audio.pre.push_back(0);
                        printf("DVR: audio gap %lld ms padded with silence\n",(long long)pad);
                    } else if(delta<-1000000) {
                        printf("DVR: audio pts jumped back %lld ms - resync\n",(long long)-delta/1000);
                    }
                }
                audio.next_pts_us=pts_us+int64_t(samples)*125;
                if(audio.aligned) {
                    for(size_t i=0;i<samples;i++)audio_push8(pcm[i]);
                    if(audio.pcm16.size()>48000)   // 6 s with no picture: drop oldest
                        audio.pcm16.erase(audio.pcm16.begin(),audio.pcm16.begin()+24000);
                    audio_encode(false);
                } else {
                    for(size_t i=0;i<samples;i++)audio.pre.push_back(pcm[i]);
                    while(audio.pre.size()>24000)audio.pre.pop_front();   // 3 s cap
                    audio_align(int64_t(ticks/90));
                }
                continue;
            }
            if(!track.is_open()) continue;
            if(audio.session && !audio.have_video_t0 && item.us) {
                audio.have_video_t0=true;audio.video_t0_us=item.us;
                audio_align(0);
            }
            put_held(item.us);
            if(audio.session && audio.aligned)audio_encode(false);
            held=std::move(item);
            have_held=true;
            ++file_frames;
            {std::lock_guard<std::mutex> lock(mutex_);state_.frames=++frames;}
        } catch(const std::exception& e) {
            requested_=false; close();
            // The writer's own reason (card full) when it gave one: the muxer's
            // failure after it says less.
            std::lock_guard<std::mutex> lock(mutex_);if(state_.error.empty())state_.error=e.what();
        }
    }
    close();
}
}
