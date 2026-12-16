#include "stream_recorder.hpp"
#include "aac_encoder.hpp"
#include "camera_track.hpp"
#include "g726.hpp"
#include "dvr_recover.hpp"
#include "dvr_library.hpp"
#include "param_sets.hpp"
#include "writer.hpp"
#include "third_party/minimp4.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <stdexcept>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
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
StreamRecorder::State StreamRecorder::state() const {std::lock_guard<std::mutex> lock(mutex_);return state_;}
void StreamRecorder::set_telemetry(std::shared_ptr<const media::TelemetrySample> sample) {
    inbox_->put_readings(std::move(sample),rec_now_us());
}
void StreamRecorder::toggle() {
    std::lock_guard<std::mutex> lock(mutex_);
    if(requested_) {requested_=false; Item item;item.kind=Item::Stop;queue_.push_back(std::move(item));}
    else {
        ++session_; requested_=true;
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
    if(item.kind==Item::Frame)item.rx=rec_now_us();
    if(item.kind==Item::Frame)++queued_frames_;
    if(item.kind==Item::Audio)++queued_audio_;
    queued_+=item.size();queue_.push_back(std::move(item));wake_.notify_one();
}
void StreamRecorder::set_parameter_sets(const std::vector<std::vector<uint8_t>>& ps) {Item i;i.kind=Item::Params;i.params=ps;enqueue(std::move(i));}
void StreamRecorder::feed(std::shared_ptr<std::vector<uint8_t>> data,uint64_t us) {Item i;i.data=std::move(data);i.us=us;enqueue(std::move(i));}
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
void StreamRecorder::feed(const bus::PictureRef& p,uint64_t us) {
    if(p->pool->free_count()<kRecordingPoolReserve) {feed(std::make_shared<std::vector<uint8_t>>(p->data(),p->data()+p->len),us);return;}
    Item i;i.picture=p;i.us=us;enqueue(std::move(i));
}
void StreamRecorder::run() {
    pthread_setname_np(pthread_self(),"dvr-mux");
    int fd=-1;
    std::unique_ptr<DvrWriter> writer;
    // The file's muxer, its parameter sets and the duration rule
    // (camera_track.hpp, as the VRX Pro's recorder writes it): a set changed
    // under the file's pictures (a new camera mode) closes it, and the
    // recording goes on in a new one (gehee/fpvOS#35).
    CameraTrack track(codec_==VideoCodec::H265,fps_);
    // The unified recording's data tracks: the IMU SEI to GPMF, the JSON
    // metadata, registered tracks (dvr/camera_track.hpp).
    track.attach(inbox_);
    auto& params=track.params();
    // frames: the recording's pictures (state_.frames), across its files;
    // file_frames: the open file's.
    uint64_t frames=0,file_frames=0;
    std::string file;
    // The open file's bytes so far (the pictures': the data tracks and the
    // index are small beside them, and the limits leave them room), and
    // whether its card has a file size limit (roll_limited).
    uint64_t file_bytes=0;
    bool roll_limited=false,roll_awaits_key=false;
    // A picture is written once the next is in: its duration is the time to
    // the next, not since the one before (DVR::run_dvr's rule). After a gap
    // the picture past it came early and then stood - a jump, then a freeze,
    // where the screen had frozen on the one before it.
    Item held;
    bool have_held=false;
    // DVR audio: the air unit's microphone as fmt 3 packets - G.726LE
    // 24 kbit/s (3 bits/sample, 8 kHz mono, codes packed LSB-first; the
    // stock ground decoder's AV_CODEC_ID_ADPCM_G726LE at 8000 Hz) -
    // decoded here and encoded into an 8 kHz AAC-LC track
    // (aac_encoder.hpp), the unified file's track after the data tracks
    // (dvr/camera_track.hpp). Any other fmt is counted and dropped. The
    // track is set on the CameraTrack before the file opens if the menu
    // switch was on at REC start; with no packets the finalized file
    // drops the empty track, and a power-cut fMP4 carries an empty
    // audio track, which players accept.
    //
    // Alignment: the audio samples are placed by their own durations
    // from 0 (silence padded, head trimmed), the offset being the first
    // packet's pts_ms against the first picture's capture stamp
    // (Item::us). That stamp is the picture's capture on the radio
    // clock whether the picture is recorded as it came or re-encoded
    // from the decoded one (dvr/strips_recording.hpp carries the
    // capture stamp through the encoder), and the video timeline
    // starts at that picture - so the offset means the same in both
    // paths, and the encoder's delay does not enter it. What can move
    // it: a first picture the encoder skipped or the muxer refused
    // (the timeline then starts at the next), bounded by a frame or
    // two, and any difference between the air unit's audio pts clock
    // and its picture capture clock, which only hardware can measure.
    struct Audio {
        bool session=false;
        std::unique_ptr<AacEncoder> enc;
        G726Decoder24k g726;
        bool aligned=false,have_pts0=false,have_video_t0=false,offset_known=false;
        int64_t pts0_ms=0,offset_ms=0,next_pts_us=-1;
        uint64_t video_t0_us=0;
        std::deque<int16_t> pre;          // 8 kHz PCM before alignment
        std::vector<int16_t> pcm16;       // 8 kHz PCM awaiting AAC frames
        uint64_t port_pkts[4]={},fmt3=0,fmt_other=0,aac_frames=0,gap_ms=0;
        void reset_file() {
            enc.reset();g726.reset();
            aligned=have_pts0=have_video_t0=offset_known=false;
            pts0_ms=offset_ms=0;next_pts_us=-1;video_t0_us=0;
            pre.clear();pcm16.clear();
        }
    } audio;
    auto audio_push8=[&](int16_t s) { audio.pcm16.push_back(s); };
    auto audio_silence_ms=[&](int64_t ms) {for(int64_t i=0;i<ms*8;i++)audio_push8(0);};
    std::vector<uint8_t> aac_frame;
    auto audio_encode=[&](bool flush) {
        if(!track.is_open() || track.audio_track()<0 || !audio.enc) {audio.pcm16.clear();return;}
        // Not before the first picture fragment: the moov written with
        // the first fragment takes its duration from the video track.
        if(!track.ticks() && !flush) return;
        while(audio.pcm16.size()>=size_t(AacEncoder::kFrameSamples) || (flush && !audio.pcm16.empty())) {
            int16_t frame[AacEncoder::kFrameSamples]={};
            const size_t n=std::min(audio.pcm16.size(),size_t(AacEncoder::kFrameSamples));
            std::copy(audio.pcm16.begin(),audio.pcm16.begin()+n,frame);
            audio.pcm16.erase(audio.pcm16.begin(),audio.pcm16.begin()+n);
            if(!audio.enc->encode(frame,aac_frame)) {printf("DVR: AAC encode failed, audio frame dropped\n");continue;}
            const int rc=track.write_audio(aac_frame.data(),aac_frame.size(),
                                         AacEncoder::kFrameSamples);
            if(rc!=MP4E_STATUS_OK) throw std::runtime_error("Recording audio write failed");
            ++audio.aac_frames;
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
    // It counted as recorded once taken
    // (state_.frames); one the muxer refuses counts as dropped instead.
    auto put_held=[&](uint64_t next_us) {
        if(!have_held) return;
        have_held=false;
        const Item h=std::move(held);
        held=Item();
        const int d=track.duration(h.us,next_us);
        const int rc=track.write_picture(h.bytes(),h.size(),d,h.rx);
        if(rc!=MP4E_STATUS_OK && rc!=MP4E_STATUS_BAD_ARGUMENTS) throw std::runtime_error("Recording write failed");
        if(rc!=MP4E_STATUS_OK) {--file_frames;std::lock_guard<std::mutex> lock(mutex_);state_.frames=--frames;++state_.dropped;}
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
        if(track.is_open() && track.audio_track()>=0) {
            try{
                if(!audio.aligned && audio.have_pts0) {
                    printf("DVR: audio never aligned (no video stamp) - buffered audio kept\n");
                    for(int16_t s:audio.pre)audio_push8(s);
                    audio.pre.clear();audio.aligned=true;
                }
                audio_encode(true);
            }catch(const std::exception&){}
        }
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
        inbox_->set_recording(false);
        {std::lock_guard<std::mutex> lock(mutex_);state_.recording=false;state_.finishing=fd>=0;}
        finish_file();
        if(audio.session) {
            printf("DVR: audio port2_pkts=%llu port3_pkts=%llu fmt3=%llu fmt_other=%llu "
                   "aac_frames=%llu gap_ms=%llu dropped=%llu offset_ms=%s\n",
                   (unsigned long long)audio.port_pkts[2],(unsigned long long)audio.port_pkts[3],
                   (unsigned long long)audio.fmt3,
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
    // A new file for the recording, named for now (the VRX Pro's names: the
    // gallery, the web view and the card's clean-up take them as
    // recordings), with a fresh muxer: its track takes no picture before a
    // keyframe, as at REC start. keep: a file just finished, which the
    // card's clean-up leaves.
    auto open_file=[&](const std::string& keep) {
        file_frames=0;file.clear();file_bytes=0;roll_wanted_=false;
        struct statvfs space{};
        if(directory_.empty()) throw std::runtime_error("No recording folder configured");
        // Room on the card first, from the oldest finished recordings.
        purge_oldest_recordings(directory_,kDvrMinFreeBytes,keep);
        if(statvfs(directory_.c_str(),&space)) throw std::runtime_error(std::string("Recording folder: ")+strerror(errno));
        if(uint64_t(space.f_bavail)*space.f_frsize<(64u<<20)) throw std::runtime_error("Less than 64 MiB recording space remains");
        std::time_t wall=std::time(nullptr);std::tm tm{};localtime_r(&wall,&tm);
        char stamp[32];std::strftime(stamp,sizeof(stamp),"%Y%m%d_%H%M%S",&tm);
        // No clock: the time is since this boot, and a number that only grows
        // keeps the gallery's order across boots (dvr_lib::next_number).
        std::string numbered;
        if(dvr_lib::clock_unset(int64_t(wall))) {
            char n[24];std::snprintf(n,sizeof(n),"_n%06lld",(long long)dvr_lib::next_number(directory_));numbered=n;
        }
        for(int suffix=0;suffix<1000;++suffix) {
            file=directory_+"/fpvOS_"+stamp+(suffix?"_"+std::to_string(suffix):"")+numbered+".mp4";
            fd=open(file.c_str(),O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0644);
            if(fd>=0 || errno!=EEXIST) break;
        }
        if(fd<0) {file.clear();throw std::runtime_error(std::string("Create recording: ")+strerror(errno));}
        struct statfs fs{};
        roll_limited=roll_forced_ || (!fstatfs(fd,&fs) && fs.f_type==0x4d44);   // MSDOS_SUPER_MAGIC: FAT16/32
        set_active(file);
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
        // The audio track is the CameraTrack's to add, in the moov with
        // the data tracks and named in the header (camera_track.hpp):
        // the encoder first, set on the track before the file opens.
        // Without it (built without vo-aacenc, or it refused the
        // parameters) the file records without audio, with no empty
        // track for players to trip on. reset_file also restarts the
        // audio timeline for a next_file.
        audio.reset_file();
        track.clear_audio();
        if(audio.session) {
            audio.enc=std::make_unique<AacEncoder>();
            if(audio.enc->ok())
                track.set_audio(AacEncoder::kSampleRate,AacEncoder::kChannels,
                                std::vector<uint8_t>(AacEncoder::kDsi,AacEncoder::kDsi+sizeof(AacEncoder::kDsi)),
                                AacEncoder::kFrameSamples);
            else audio.enc.reset();
        }
        if(!track.open(writer.get(),width_,height_,true)) throw std::runtime_error("Cannot open MP4 writer");
        if(audio.session)
            printf("DVR: audio track %s (AAC-LC %d Hz mono from fmt3 G.726)\n",
                   track.audio_track()>=0?"on":"unavailable, no audio track",AacEncoder::kSampleRate);
        header();
        {std::lock_guard<std::mutex> lock(mutex_);state_.file=file;}
    };
    // The stream's parameter sets changed under the open file's pictures:
    // that file is finished as if REC had been pressed, and the recording
    // goes on in a new one with the new sets in its own hvcC. One decoder
    // configuration cannot hold both modes - their sets share ids. The
    // recording stays on throughout (state_.recording, each file with its
    // own data tracks); it ends only if the card fails either file.
    auto next_file=[&] {
        const std::string done=file;
        if(!finish_file()) throw std::runtime_error("Recording storage write failed");
        printf("DVR: %s done at %llu pictures - the stream's parameter sets changed\n",
               done.c_str(),(unsigned long long)file_frames);
        open_file(done.substr(done.find_last_of('/')+1));
        int w=0,h=0;stream_size(w,h);
        printf("DVR: recording -> %s (%dx%d)\n",file.c_str(),w,h);
    };
    // The card's file size limit near: the open file is finished with the
    // picture before `next_us` as its last, and the recording goes on in a new
    // one, which takes the picture in hand as its first (a keyframe, or the
    // hard limit was reached and the file waits for one).
    auto roll_file=[&](uint64_t next_us) {
        const std::string done=file;
        const uint64_t bytes=file_bytes;
        try{put_held(next_us);}catch(const std::exception&){}
        if(!finish_file()) throw std::runtime_error("Recording storage write failed");
        printf("DVR: %s done at %llu MiB, the card's file size limit near - the recording goes on in a new file\n",
               done.c_str(),(unsigned long long)(bytes>>20));
        open_file(done.substr(done.find_last_of('/')+1));
        printf("DVR: recording -> %s\n",file.c_str());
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
                close(); frames=0; roll_awaits_key=false;
                audio=Audio();audio.session=audio_want_.load();audio_session_=audio.session;
                audio_dropped_=0;
                if(audio.session)printf("DVR: audio recording on (menu switch)\n");
                {std::lock_guard<std::mutex> lock(mutex_);state_.error.clear();state_.frames=state_.dropped=0;}
                inbox_->set_recording(true);
                open_file(std::string());
                {std::lock_guard<std::mutex> lock(mutex_);state_.recording=true;}
                continue;
            }
            if(item.kind==Item::Audio) {
                if(!track.is_open() || !audio.session) continue;
                if(item.port>=0 && item.port<4)++audio.port_pkts[item.port];
                if(item.fmt!=3) {
                    if(++audio.fmt_other==1 || audio.fmt_other%100==0)
                        printf("DVR: audio fmt=%d not fmt3 G.726, dropped (count %llu)\n",
                               item.fmt,(unsigned long long)audio.fmt_other);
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
                    audio_align(int64_t(track.ticks()/90));
                }
                continue;
            }
            if(!track.is_open()) continue;
            if(roll_limited) {
                const uint64_t at=roll_at_,hard=roll_hard_;
                const bool key=keyframe_in(codec_,item.bytes(),item.size());
                if(file_frames && at && file_bytes>=at) {
                    if(key || (hard && file_bytes>=hard)) {roll_file(item.us);roll_awaits_key=!key;}
                    else roll_wanted_=true;   // the sink asks the air unit for one
                }
                // A file begun at the hard limit takes no picture before a
                // keyframe: one is asked for until it has come.
                if(key) {roll_awaits_key=false;roll_wanted_=false;}
                else if(roll_awaits_key) roll_wanted_=true;
            }
            if(!roll_awaits_key) file_bytes+=item.size();   // (pictures the new file does not take are not in it)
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
