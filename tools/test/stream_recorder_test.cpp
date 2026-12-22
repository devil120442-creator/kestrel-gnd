#include "dvr/stream_recorder.hpp"
#include "dvr/dvr_sink.hpp"
#include "dvr/dvr_library.hpp"
#include "dvr/writer.hpp"
#include "third_party/minimp4.h"
#include "recording_fixture.hpp"
#include "recording_fixture_mode2.hpp"
#include "dvr/telemetry_track.hpp"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <stdexcept>
#include <thread>
#include <unistd.h>
namespace {
void check(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}
template<class F> void wait(F f) {for(int i=0;i<2000;++i) {if(f())return;std::this_thread::sleep_for(std::chrono::milliseconds(2));}throw std::runtime_error("Recorder timeout");}
// A recording as minimp4's demuxer reads it: its size, its pictures, and the
// parameter sets of its one hvcC (Annex-B, in the order there).
struct Clip {unsigned width=0,height=0,samples=0;std::vector<std::vector<uint8_t>> sets;std::vector<uint8_t> first;};
Clip demux(const std::string& path) {
    FILE* f=fopen(path.c_str(),"rb");check(f,"Recording exists");
    fseek(f,0,SEEK_END);const auto size=ftell(f);
    MP4D_demux_t m{};
    check(MP4D_open(&m,[](int64_t off,void* buf,size_t n,void* ctx)->int {FILE* f=static_cast<FILE*>(ctx);return fseek(f,off,SEEK_SET)||fread(buf,1,n,f)!=n;},f,size),"Recording can be demuxed");
    Clip c;
    const auto& t=m.track[0];
    c.width=t.SampleDescription.video.width;c.height=t.SampleDescription.video.height;c.samples=t.sample_count;
    check(m.track_count>=1 && t.dsi_bytes>=23,"The HEVC track first, with its hvcC");
    unsigned at=23;
    for(unsigned a=0;a<t.dsi[22];++a) {
        check(at+3<=t.dsi_bytes,"hvcC array header");
        const unsigned count=(t.dsi[at+1]<<8)|t.dsi[at+2];at+=3;
        for(unsigned i=0;i<count;++i) {
            check(at+2<=t.dsi_bytes,"hvcC unit size");
            const unsigned n=(t.dsi[at]<<8)|t.dsi[at+1];at+=2;
            check(at+n<=t.dsi_bytes,"hvcC unit");
            std::vector<uint8_t> p{0,0,0,1};p.insert(p.end(),t.dsi+at,t.dsi+at+n);c.sets.push_back(std::move(p));at+=n;
        }
    }
    if(c.samples) {
        unsigned bytes=0,dur=0,ts=0;
        const auto off=MP4D_frame_offset(&m,0,0,&bytes,&ts,&dur);
        std::vector<uint8_t> s(bytes);fseek(f,(long)off,SEEK_SET);check(fread(s.data(),1,bytes,f)==bytes && bytes>4,"Read first sample");
        c.first={0,0,0,1};c.first.insert(c.first.end(),s.begin()+4,s.end());
    }
    MP4D_close(&m);fclose(f);
    return c;
}
}
int main(int argc,char** argv) {
 try {
    char dir[]="stream-recorder-test-XXXXXX";check(mkdtemp(dir),"Create recording test folder");
    std::vector<std::string> files;
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        rec.set_parameter_sets(recording_ps);
        for(int pass=0;pass<2;++pass) {
            rec.toggle();wait([&]{return rec.state().recording;});
            auto telemetry=std::make_shared<media::TelemetrySample>();telemetry->values["battery_v"]=16.4;
            rec.set_telemetry(telemetry);
            for(size_t i=0;i<recording_frames.size();++i)
                rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),1000000+i*16667);
            wait([&]{return rec.state().frames==recording_frames.size();});
            files.push_back(rec.state().file); rec.stop();
            wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
            check(rec.state().error.empty(),"Successful recording has no error");
            FILE* file=fopen(files.back().c_str(),"rb");check(file,"Recorded file exists");
            fseek(file,0,SEEK_END);const auto size=ftell(file);
            MP4D_demux_t mp4{};
            check(MP4D_open(&mp4,[](int64_t off,void* buf,size_t n,void* ctx)->int {FILE* f=static_cast<FILE*>(ctx);return fseek(f,off,SEEK_SET)||fread(buf,1,n,f)!=n;},file,size),"Recorded MP4 can be demuxed");
            check(mp4.track_count>=1 && mp4.track[0].sample_count==8,"All eight HEVC pictures retained");
            // the unified recording's JSON track after it (no GPMF: no IMU SEI came)
            check(mp4.track_count==2 && mp4.track[1].handler_type==0x6d657461,"The JSON metadata track, its GPMF track left out empty");
            check(mp4.track[0].SampleDescription.video.width==64 && mp4.track[0].SampleDescription.video.height==64,"MP4 geometry matches source");
            MP4D_close(&mp4);fclose(file);
            const double duration=dvr_lib::mp4_duration(files.back());
            check(duration>.13 && duration<.14,"MP4 uses 60fps capture timestamps");
        }
        check(files[0]!=files[1],"Same-second recording names cannot overwrite earlier clips");
        // A gap in the stream (a radio dropout): the picture before it lasts
        // until the next one, the one after it the usual time - not the other
        // way (shown early, then holding through the gap).
        rec.toggle();wait([&]{return rec.state().recording;});
        for(size_t i=0;i<recording_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),1000000+i*16667+(i>=5?500000:0));
        wait([&]{return rec.state().frames==recording_frames.size();});
        const std::string gap=rec.state().file;rec.stop();
        wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        FILE* g=fopen(gap.c_str(),"rb");check(g,"Gap recording exists");
        fseek(g,0,SEEK_END);const auto gsize=ftell(g);
        MP4D_demux_t gm{};
        check(MP4D_open(&gm,[](int64_t off,void* buf,size_t n,void* ctx)->int {FILE* f=static_cast<FILE*>(ctx);return fseek(f,off,SEEK_SET)||fread(buf,1,n,f)!=n;},g,gsize),"Gap recording can be demuxed");
        const auto& gt=gm.track[0];
        check(gt.sample_count==8 && gt.timestamp_count==8,"Gap recording keeps every picture, one time each");
        const unsigned scale=gt.timescale?gt.timescale:90000;
        const double before=double(gt.duration[4])/scale, after=double(gt.duration[5])/scale;
        check(before>.51 && before<.52 && after>.016 && after<.018,"The picture before a gap holds through it, the one after does not");
        MP4D_close(&gm);fclose(g);
        check(std::filesystem::path(files[0]).filename().string().rfind("fpvOS_",0)==0,"Recordings take the VRX Pro's names");
    }
    // A camera mode change under a recording (gehee/fpvOS#35): the file with
    // the first mode's pictures is finished, and the recording goes on in a
    // new one - each with its own mode's VPS/SPS/PPS, once.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        rec.set_parameter_sets(recording_ps);
        rec.toggle();wait([&]{return rec.state().recording;});
        auto telemetry=std::make_shared<media::TelemetrySample>();telemetry->values["battery_v"]=15.2;
        rec.set_telemetry(telemetry);
        for(size_t i=0;i<recording_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),1000000+i*16667);
        wait([&]{return rec.state().frames==recording_frames.size();});
        const std::string first=rec.state().file;
        rec.set_parameter_sets(recording_ps);   // the same sets again: nothing changes
        for(size_t i=0;i<recording_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),1200000+i*16667);
        wait([&]{return rec.state().frames==2*recording_frames.size();});
        check(rec.state().file==first,"The same parameter sets again keep the file");
        rec.set_parameter_sets(mode2_ps);
        // A picture of the new mode before its keyframe: the new file does not start on it.
        rec.feed(std::make_shared<std::vector<uint8_t>>(mode2_frames[1]),1390000);
        for(size_t i=0;i<mode2_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(mode2_frames[i]),1400000+i*16667);
        wait([&]{const auto s=rec.state();return s.frames+s.dropped==2*recording_frames.size()+mode2_frames.size()+1;});
        const auto during=rec.state();
        check(during.recording && during.file!=first,"The recording goes on in a new file");
        check(during.frames==2*recording_frames.size()+mode2_frames.size() && during.dropped==1,
              "The new file takes no picture before its keyframe; the recording counts on across files");
        check(std::filesystem::path(during.file).filename().string().rfind("fpvOS_",0)==0,"The new file takes the recordings' name");
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        check(rec.state().error.empty(),"A mode change is not an error");
        const Clip a=demux(first),b=demux(during.file);
        check(a.samples==2*recording_frames.size() && a.width==64 && a.height==64,"The first file keeps the first mode's pictures and size");
        check(a.sets==recording_ps,"The first file has the first mode's VPS/SPS/PPS, once each");
        check(a.first==recording_frames[0],"The first file starts on its keyframe");
        check(b.samples==mode2_frames.size() && b.width==64 && b.height==32,"The second file has the new mode's pictures and size");
        check(b.sets==mode2_ps,"The second file has the new mode's VPS/SPS/PPS, once each");
        check(b.first==mode2_frames[0],"The second file starts on the new mode's keyframe");
        for(const auto& f:{first,during.file})
            check(!std::filesystem::exists(f+".telemetry.jsonl"),"No sidecar: the readings are each file's JSON track");
        files.push_back(first);files.push_back(during.file);
    }
    // A card with a file size limit (FAT: 4 GiB): past the first limit the
    // recording goes on in a new file at the next keyframe, no picture lost;
    // past the hard one at once, the new file waiting for its keyframe.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        rec.set_parameter_sets(recording_ps);
        rec.set_roll_bytes(60,1000000);   // a few pictures in
        rec.toggle();wait([&]{return rec.state().recording;});
        const size_t n=recording_frames.size();
        for(size_t i=0;i<n;++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),3000000+i*16667);
        wait([&]{return rec.state().frames==n;});
        const std::string first=rec.state().file;
        check(rec.wants_keyframe(),"Past the limit without a keyframe: one is asked for, the file kept");
        for(size_t i=0;i<n;++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),3000000+(n+i)*16667);
        wait([&]{return rec.state().frames==2*n;});
        const auto during=rec.state();
        check(during.recording && during.file!=first && !during.dropped,"At the keyframe the recording goes on in a new file, every picture kept");
        check(std::filesystem::path(during.file).filename().string().rfind("fpvOS_",0)==0,"The new file takes the recordings' name");
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        check(rec.state().error.empty(),"A new file for the card's limit is not an error");
        const Clip a=demux(first),b=demux(during.file);
        check(a.samples==n && a.sets==recording_ps && a.first==recording_frames[0],"The first file: its pictures up to the keyframe, playable");
        check(b.samples==n && b.sets==recording_ps && b.first==recording_frames[0],"The second file starts on that keyframe, with the sets");
        files.push_back(first);files.push_back(during.file);

        dvr::StreamRecorder hard(dir,VideoCodec::H265,64,64,60);
        hard.set_parameter_sets(recording_ps);
        hard.set_roll_bytes(40,60);
        hard.toggle();wait([&]{return hard.state().recording;});
        for(size_t i=0;i<n;++i)
            hard.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),4000000+i*16667);
        wait([&]{const auto s=hard.state();return s.frames+s.dropped==n;});
        const std::string cut=hard.state().file;
        check(hard.wants_keyframe(),"A file begun at the hard limit asks for its keyframe");
        for(size_t i=0;i<2;++i)   // (a third would pass this test's first limit again)
            hard.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),4000000+(n+i)*16667);
        wait([&]{const auto s=hard.state();return s.frames+s.dropped==n+2;});
        const std::string last=hard.state().file;
        check(last==cut && !hard.wants_keyframe(),"Its keyframe come, that file takes the pictures");
        hard.stop();wait([&]{const auto s=hard.state();return !s.recording && !s.finishing;});
        check(hard.state().error.empty() && hard.state().dropped>0,"The hard limit: pictures before the next file's keyframe are dropped, said so");
        const Clip c=demux(last);
        check(c.samples==2 && c.first==recording_frames[0],"The file the recording ended in starts on a keyframe");
    }
    // New sets before the recording's first picture (it started on the mode
    // before's): they replace the file's, no second file.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        rec.set_parameter_sets(recording_ps);
        rec.toggle();wait([&]{return rec.state().recording;});
        const std::string started=rec.state().file;
        rec.set_parameter_sets(mode2_ps);
        for(size_t i=0;i<mode2_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(mode2_frames[i]),2000000+i*16667);
        wait([&]{return rec.state().frames==mode2_frames.size();});
        check(rec.state().file==started,"Sets before the first picture keep the file");
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        const Clip c=demux(started);
        check(c.samples==mode2_frames.size() && c.width==64 && c.height==32 && c.sets==mode2_ps,"The file has only the sets its pictures use, sized from them");
        files.push_back(started);
    }
    {
        dvr::StreamRecorder missing(std::string(dir)+"/missing",VideoCodec::H265,64,64,60);
        missing.toggle();wait([&]{return !missing.state().error.empty();});
        check(!missing.is_recording(),"Failed open clears recording state");
    }
    {
        int fd=open("/dev/full",O_WRONLY);check(fd>=0,"Open failing storage");
        int failures=0; std::string reason;
        DvrWriter writer(fd,"","",[&](const char* why){++failures;reason=why;},1024);
        uint8_t b[16]{};writer.write(0,b,sizeof(b));
        check(!writer.finish(),"Storage failures propagate after asynchronous drain");
        check(failures==1 && reason=="CARD FULL","Shared writer reports one failure to the recorder");
        check(writer.write(0,b,sizeof(b))!=0,"Failed writer rejects further data");close(fd);
    }
    {
        const auto storage=std::filesystem::path(dir)/"cleanup";
        std::filesystem::create_directory(storage);
        std::filesystem::create_directory(storage/".thumbs");
        for(const char* name:{"fpvOS_old.mp4","kestrel_old.h265","recording_old.mp4","fpvOS_active.mp4","fpvOS_radio.log","other.mp4",
                              "fpvOS_old.mp4.telemetry.jsonl",".thumbs/fpvOS_old.mp4.jpg",".thumbs/other.mp4.jpg"}) {
            FILE* f=fopen((storage/name).c_str(),"w");check(f,"Create storage fixture");fputs("data",f);fclose(f);
        }
        check(reclaimable_recording_bytes(storage.string(),"fpvOS_active.mp4")==20,"Reclaimable: finished recordings and their companions");
        check(purge_oldest_recordings(storage.string(),UINT64_MAX,"fpvOS_active.mp4")==20,"Reclaim only finished recordings, with their companions");
        check(std::filesystem::exists(storage/"fpvOS_active.mp4") && std::filesystem::exists(storage/"fpvOS_radio.log") &&
              std::filesystem::exists(storage/"other.mp4") && std::filesystem::exists(storage/".thumbs/other.mp4.jpg"),
              "Keep active video, radio logs and unrelated files");
        check(!std::filesystem::exists(storage/"fpvOS_old.mp4.telemetry.jsonl") && !std::filesystem::exists(storage/".thumbs/fpvOS_old.mp4.jpg"),
              "A purged recording takes its sidecar and thumbnail with it");
    }
    // The shared stream sink asks for a keyframe and never starts a file on P frames.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        DvrSink sink(VideoCodec::H265,rec);sink.on_parameter_sets(recording_ps);
        std::vector<uint8_t> memory(16*1024);bus::PicturePool pool(memory.data(),16,1024,0);
        auto send=[&](size_t i) {auto p=pool.acquire();check(bool(p),"Picture pool available");
            std::memcpy(p->data(),recording_frames[i].data(),recording_frames[i].size());p->len=recording_frames[i].size();p->pts=2000000+i*16667;p->whole=1;sink.on_picture(p);};
        rec.toggle();wait([&]{return rec.state().recording;});send(1);
        wait([&]{return sink.take_keyframe_request();});check(rec.state().frames==0,"P frames wait for random access");
        send(0);wait([&]{return rec.state().frames==1;});files.push_back(rec.state().file);
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
    }
    // The recording made of something else (dvr/strips_recording's encoder,
    // here mode2's pictures), then of the stream and back, as a camera mode
    // changes: each file whole, with the sets of its own pictures only.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        std::atomic<bool> others{true};
        DvrSink sink(VideoCodec::H265,rec,[&]{return others.load();});
        std::vector<uint8_t> memory(16*1024);bus::PicturePool pool(memory.data(),16,1024,0);
        uint64_t us=2000000;
        auto stream=[&](size_t i) {auto p=pool.acquire();check(bool(p),"Picture pool available");
            std::memcpy(p->data(),recording_frames[i].data(),recording_frames[i].size());p->len=recording_frames[i].size();p->pts=us+=16667;p->whole=1;sink.on_picture(p);};
        auto encoded=[&](size_t i) {rec.feed(std::make_shared<std::vector<uint8_t>>(mode2_frames[i]),us+=16667);};
        rec.toggle();wait([&]{return rec.state().recording;});
        const std::string first=rec.state().file;
        rec.set_parameter_sets(mode2_ps);encoded(0);
        sink.on_parameter_sets(recording_ps);   // the air unit's, meanwhile: not this file's
        stream(0);
        for(size_t i=1;i<mode2_frames.size();++i)encoded(i);
        wait([&]{return rec.state().frames==mode2_frames.size();});
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        check(rec.state().file==first && rec.state().frames==mode2_frames.size(),"The stream's sets and pictures leave an encoded recording alone");
        others=false;
        for(size_t i=0;i<recording_frames.size();++i)stream(i);
        wait([&]{return rec.state().frames==mode2_frames.size()+recording_frames.size();});
        const std::string second=rec.state().file;
        check(second!=first,"The stream goes on in a new file");
        others=true;stream(1);   // (the sink winds up)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        rec.set_parameter_sets(mode2_ps);
        for(size_t i=0;i<mode2_frames.size();++i)encoded(i);
        wait([&]{return rec.state().frames==2*mode2_frames.size()+recording_frames.size();});
        const std::string third=rec.state().file;
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        const Clip a=demux(first),b=demux(second),c=demux(third);
        check(a.samples==mode2_frames.size() && a.sets==mode2_ps,"First file: the encoder's pictures and sets");
        check(b.samples==recording_frames.size() && b.sets==recording_ps && b.width==64 && b.height==64,"Second file: the stream's");
        check(third!=second && c.samples==mode2_frames.size() && c.sets==mode2_ps,"Third file: the encoder's again");
        // A new recording of the stream after an encoded one: the recorder
        // still held the encoder's sets.
        others=false;
        rec.toggle();wait([&]{return rec.state().recording;});
        const std::string fourth=rec.state().file;
        for(size_t i=0;i<recording_frames.size();++i)stream(i);
        wait([&]{return rec.state().frames==recording_frames.size();});
        check(rec.state().file==fourth,"No second file for it");
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        const Clip d=demux(fourth);
        check(d.samples==recording_frames.size() && d.sets==recording_ps,"A stream recording after an encoded one has the stream's sets");
        for(const auto& f:{first,second,third,fourth})files.push_back(f);
    }
    // The air unit's IMU samples (suffix SEI after each picture's last slice,
    // handed over after the picture) leave the pictures for the GPMF track
    // (the unified recording, dvr/rec_tracks.hpp): no picture keeps them, and
    // the file has the GPMF track between the video and the JSON one.
    {
        dvr::StreamRecorder rec(dir,VideoCodec::H265,64,64,60);
        DvrSink sink(VideoCodec::H265,rec);sink.on_parameter_sets(recording_ps);
        std::vector<uint8_t> memory(16*1024);bus::PicturePool pool(memory.data(),16,1024,0);
        // one IMU message, one sample: UUID, version 1, flags, picture, pts, t0, n, LSBs, the sample
        auto sei=[](uint64_t pts) {
            std::vector<uint8_t> p{'k','e','s','t','r','e','l','-','a','i','r','-','I','M','U','1',1,0,0,0};
            for(int i=0;i<8;i++)p.push_back(uint8_t(pts>>(8*i)));
            for(int i=0;i<8;i++)p.push_back(uint8_t(pts>>(8*i)));
            for(int v:{1,164,2048,0,100,200,300,0,0,2048})for(int i=0;i<2;i++)p.push_back(uint8_t(v>>(8*i)));
            std::vector<uint8_t> n{40<<1,1,5,uint8_t(p.size())};
            int zeros=0;
            for(uint8_t c:p){if(zeros>=2 && c<=3){n.push_back(3);zeros=0;}n.push_back(c);zeros=c==0?zeros+1:0;}
            n.push_back(0x80);return n;};
        rec.toggle();wait([&]{return rec.state().recording;});
        for(size_t i=0;i<recording_frames.size();++i) {
            auto p=pool.acquire();check(bool(p),"Picture pool available");
            std::memcpy(p->data(),recording_frames[i].data(),recording_frames[i].size());p->len=recording_frames[i].size();
            p->pts=3000000+i*16667;p->whole=1;sink.on_picture(p);
            const auto s=sei(p->pts);sink.on_suffix_sei(s.data(),s.size(),p->pts);
        }
        // Each picture goes once the next is in: the first (before any SEI was
        // seen) at once, the last held.
        wait([&]{return rec.state().frames==recording_frames.size()-1;});
        const std::string imu=rec.state().file;rec.stop();
        wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        FILE* f=fopen(imu.c_str(),"rb");check(f,"IMU recording exists");
        fseek(f,0,SEEK_END);const auto size=ftell(f);
        MP4D_demux_t m{};
        check(MP4D_open(&m,[](int64_t off,void* buf,size_t n,void* ctx)->int {FILE* f=static_cast<FILE*>(ctx);return fseek(f,off,SEEK_SET)||fread(buf,1,n,f)!=n;},f,size),"IMU recording can be demuxed");
        check(m.track[0].sample_count>=recording_frames.size()-2,"One sample a picture, none for the SEI");
        check(m.track_count==3 && m.track[1].sample_count>=1,"The GPMF track has the IMU's samples");
        for(unsigned i=0;i<m.track[0].sample_count;++i) {
            unsigned bytes=0,dur=0,ts=0;
            const auto off=MP4D_frame_offset(&m,0,i,&bytes,&ts,&dur);
            std::vector<uint8_t> s(bytes);fseek(f,(long)off,SEEK_SET);check(fread(s.data(),1,bytes,f)==bytes,"Read sample");
            size_t at=0;int nals=0;
            while(at+4<=s.size()) {
                const size_t n=(size_t(s[at])<<24)|(size_t(s[at+1])<<16)|(size_t(s[at+2])<<8)|s[at+3];
                check(at+4+n<=s.size(),"NAL lengths add up to the sample");
                check(((s[at+4]>>1)&0x3f)<=31,"Only the picture's slice: its IMU SEI left it");
                at+=4+n;nals++;
            }
            check(nals==1,"One NAL unit a picture");
        }
        MP4D_close(&m);fclose(f);
    }
    if(argc>1) std::filesystem::copy_file(files.front(),argv[1],std::filesystem::copy_options::overwrite_existing);
    check(!std::filesystem::exists(files.front()+".telemetry.jsonl"),"No sidecar written");
    // The card stops taking a recording part way (here a file size limit,
    // EFBIG): the muxer cannot make the file plain, so the recorder
    // finalizes what reached the card - the clip plays now, not only after
    // the next start's recovery.
    {
        const auto cut=std::filesystem::path(dir)/"cut";std::filesystem::create_directory(cut);
        dvr::StreamRecorder rec(cut.string(),VideoCodec::H265,64,64,60);
        rec.set_parameter_sets(recording_ps);
        rec.toggle();wait([&]{return rec.state().recording;});
        for(size_t i=0;i<recording_frames.size();++i)
            rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[i]),1000000+i*16667);
        wait([&]{return rec.state().frames==recording_frames.size();});
        const std::string clip=rec.state().file;
        struct rlimit was{};check(!getrlimit(RLIMIT_FSIZE,&was),"Read the file size limit");
        std::signal(SIGXFSZ,SIG_IGN);
        struct rlimit cap=was;cap.rlim_cur=64*1024;check(!setrlimit(RLIMIT_FSIZE,&cap),"Limit file sizes");
        // A picture the limit cuts off part way, and one after it to send it.
        auto big=std::make_shared<std::vector<uint8_t>>(recording_frames[1]);big->insert(big->end(),100000,0x55);
        rec.feed(big,1000000+8*16667);
        rec.feed(std::make_shared<std::vector<uint8_t>>(recording_frames[2]),1000000+9*16667);
        wait([&]{return rec.state().frames==recording_frames.size()+2;});
        // Written out as REC stops (the writer buffers): the limit cuts the big picture there.
        rec.stop();wait([&]{const auto s=rec.state();return !s.recording && !s.finishing;});
        check(!setrlimit(RLIMIT_FSIZE,&was),"Restore the file size limit");
        std::signal(SIGXFSZ,SIG_DFL);
        check(!rec.state().error.empty(),"The card failure is reported");
        const Clip c=demux(clip);
        check(c.samples==recording_frames.size() && c.sets==recording_ps,"What reached the card plays, the cut-off picture dropped");
        std::ifstream in(clip,std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
        check(bytes.size()>16,"The cut recording has its boxes");
        const size_t ftyp=(size_t(uint8_t(bytes[0]))<<24)|(size_t(uint8_t(bytes[1]))<<16)|(size_t(uint8_t(bytes[2]))<<8)|uint8_t(bytes[3]);
        check(ftyp+8<=bytes.size() && bytes.compare(ftyp+4,4,"free")==0,"The cut recording is plain: its fragmented moov set aside");
    }
    std::filesystem::remove_all(dir);
    puts("PASS: HEVC MP4 samples/timing, collision-free names, missing/full storage, keyframe recovery");return 0;
 } catch(const std::exception& e) {fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
