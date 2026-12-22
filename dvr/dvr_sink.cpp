#include "dvr/dvr_sink.hpp"
#include "dvr/param_sets.hpp"

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <ctime>



static uint64_t now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL;
}

// The radio's pool keeps this many buffers free (dvr/recording_target.hpp).
static constexpr int kPoolReserve = kRecordingPoolReserve;

DvrSink::DvrSink(VideoCodec codec, RecordingTarget& target, std::function<bool()> screen_rec)
    : codec_(codec), target_(target), screen_rec_(std::move(screen_rec)) {
    ring_.set_waker(&wake_);
    thread_ = std::thread(&DvrSink::run, this);
}

DvrSink::~DvrSink() {
    stop_.store(true);
    wake_.poke();
    thread_.join();
}

// ---- the radio thread ----------------------------------------------------------------

bool DvrSink::post(Item&& it) {
    if (ps_owed_) {                                // the parameter sets first, in order
        Item p;
        p.kind = Item::Params;
        p.ps = ps_owed_;
        if (!ring_.push(std::move(p))) return false;
        ps_owed_.reset();
    }
    return ring_.push(std::move(it));
}

void DvrSink::on_parameter_sets(const std::vector<std::vector<uint8_t>>& ps) {
    ps_owed_ = std::make_shared<const std::vector<std::vector<uint8_t>>>(ps);   // the newest wins
    Item p;
    p.kind = Item::Params;
    p.ps = ps_owed_;
    if (ring_.push(std::move(p))) ps_owed_.reset();
}

// pic->pts is the picture's time: its capture stamp, else its arrival.
void DvrSink::on_picture(const bus::PictureRef& pic) {
    const bool others = screen_rec_ && screen_rec_();
    if (others || !target_.is_recording()) {
        if (rec_queued_) {                         // the end of one: the sink's thread winds it up
            Item it;
            it.kind = Item::Stopped;
            if (post(std::move(it))) rec_queued_ = false;
        }
        return;
    }
    rec_queued_ = true;
    Item it;
    it.pts = pic->pts;
    it.session = target_.session();
    it.whole = pic->whole;
    if (pic->pool->free_count() < kPoolReserve) {
        static uint64_t copied = 0;
        if (++copied <= 3 || copied % 1000 == 0)
            printf("DVR: behind - picture copied out of the radio's pool (%llu so far)\n",
                   (unsigned long long)copied);
        it.copy = std::make_shared<std::vector<uint8_t>>(pic->data(), pic->data() + pic->len);
    } else {
        it.pic = pic;
    }
    post(std::move(it));
}

void DvrSink::on_suffix_sei(const uint8_t* nal, size_t len, uint64_t pts) {
    if (!rec_queued_ || !target_.is_recording() || len < 3 || (screen_rec_ && screen_rec_())) return;
    Item it;
    it.kind = Item::SuffixSei;
    it.pts = pts;
    it.session = target_.session();
    it.copy = std::make_shared<std::vector<uint8_t>>(len + 4);
    uint8_t* d = it.copy->data();
    d[0] = d[1] = d[2] = 0; d[3] = 1;
    memcpy(d + 4, nal, len);
    post(std::move(it));
}

// ---- the sink's thread -----------------------------------------------------------------

void DvrSink::run() {
    pthread_setname_np(pthread_self(), "dvr_in");
    Item it;
    uint64_t dropped = 0;
    while (!stop_.load()) {
        wake_.wait(500000);
        while (ring_.pop(it)) {
            take(it);
            it = Item();                           // the pool buffer goes back now, not at the next one
        }
        const uint64_t d = ring_.drops();
        if (d != dropped) {
            printf("DVR: %llu pictures came faster than the recording took them (%llu so far)\n",
                   (unsigned long long)(d - dropped), (unsigned long long)d);
            dropped = d;
        }
    }
}

void DvrSink::take(Item& it) {
    if (it.kind == Item::Params) {
        // A set changed (a new camera mode): the recording goes on in a new
        // file (StreamRecorder, DVR::next_file) whose track takes no picture
        // before a keyframe - one waited for and asked for, as at REC start.
        // A set only added (another PPS id) goes into the same file.
        if (last_ps_ && RecordingParamSets::changed(codec_ == VideoCodec::H265, *last_ps_, *it.ps)) keyed_ = false;
        last_ps_ = it.ps;
        // Not while the recording is made of something else, with sets of its
        // own: given to it when it is of the stream again, below.
        if (!(screen_rec_ && screen_rec_())) target_.set_parameter_sets(*it.ps);
        if (codec_ == VideoCodec::H265) repair_.set_parameter_sets(*it.ps);
        return;
    }
    if (it.kind == Item::SuffixSei) {
        if (it.session != session_ || !rec_was_) return;
        sei_seen_ = true;
        if (have_held_ && it.pts == held_key_ && held_sei_.size() + it.copy->size() <= 64 * 1024)
            held_sei_.insert(held_sei_.end(), it.copy->begin(), it.copy->end());
        return;
    }
    if (it.kind == Item::Stopped) {
        put_held();
        sei_seen_ = false;
        if (rec_was_ && (repair_.pictures_filled() || repair_.slices_filled()))
            printf("DVR: the radio lost %u pictures and %u slices of that recording - copies put in their place\n",
                   repair_.pictures_filled(), repair_.slices_filled());
        rec_was_ = false;
        keyed_ = false;
        return;
    }
    RecordingTarget &rec = target_;
    if (!rec.is_recording() || it.session != rec.session()) return;
    if (session_ != it.session) {
        session_ = it.session; rec_was_ = false; keyed_ = false;
        have_held_ = false; held_ = Item(); held_sei_.clear(); sei_seen_ = false;   // the last one's
    }
    if (!rec_was_) {
        rec_was_ = true;
        repair_.reset();
        // The target may hold another source's sets (dvr/strips_recording's
        // encoder, of the last recording or of this one until now): the
        // stream's before its pictures. The same again change nothing.
        if (last_ps_) target_.set_parameter_sets(*last_ps_);
    }
    const uint8_t* data = it.copy ? it.copy->data() : it.pic->data();
    const size_t len = it.copy ? it.copy->size() : it.pic->len;
    // A recording of the camera's stream starts on a keyframe: the MP4 writer
    // takes no picture before one. With intra refresh the air unit sends
    // none unless asked, so a recording got none at all ("0 pictures
    // written"). While a recording has had no keyframe, one is asked for
    // every second, as the resync does.
    if (!keyed_) {
        if (has_keyframe(data, len)) {
            keyed_ = true;
        } else if (now_ms() - idr_asked_ms_ >= 1000) {
            idr_asked_ms_ = now_ms();
            printf("ar8030: recording without a keyframe yet - asking for one\n");
            keyframe_wanted_.store(true);   // the radio asks, after its next picture
        }
    }
    if (!keyed_) return;
    // A recording that is to go on in a new file (the card's file size limit,
    // StreamRecorder) does so at a keyframe: asked for as above, the pictures
    // recorded meanwhile.
    if (rec.wants_keyframe() && !has_keyframe(data, len) && now_ms() - idr_asked_ms_ >= 1000) {
        idr_asked_ms_ = now_ms();
        printf("ar8030: the recording needs a keyframe for its next file - asking for one\n");
        keyframe_wanted_.store(true);
    }
    // A picture or slice the radio lost: a copy in its place, so the pictures
    // after it find what they refer to - Apple's decoder stopped at the first
    // loss and waited for a keyframe that never came (see dvr/hevc_repair).
    // Copy pictures in place of lost ones carry no SEI: their samples were
    // lost with them.
    const uint64_t key = it.pts;
    if (codec_ == VideoCodec::H265 && repair_.active()) {
        const std::vector<uint8_t> au(data, data + len);
        auto units = repair_.process(au, it.pts, it.whole);
        for (size_t i = 0; i < units.size(); i++) {
            Item u;
            u.copy = std::make_shared<std::vector<uint8_t>>(std::move(units[i].au));
            u.pts = units[i].us;
            put_held();
            if (i + 1 < units.size()) rec.feed(u.copy, u.pts);
            else { held_key_ = key; put(std::move(u)); }
        }
        return;
    }
    put_held();
    held_key_ = key;
    put(std::move(it));
}

void DvrSink::put(Item&& pic) {
    if (!sei_seen_) {
        if (pic.copy) target_.feed(pic.copy, pic.pts);
        else target_.feed(pic.pic, pic.pts);
        return;
    }
    held_ = std::move(pic);
    have_held_ = true;
}

void DvrSink::put_held() {
    if (!have_held_) return;
    have_held_ = false;
    Item it = std::move(held_);
    held_ = Item();
    if (held_sei_.empty()) {
        if (it.copy) target_.feed(it.copy, it.pts);
        else target_.feed(it.pic, it.pts);
        return;
    }
    const uint8_t* data = it.copy ? it.copy->data() : it.pic->data();
    const size_t len = it.copy ? it.copy->size() : it.pic->len;
    auto au = std::make_shared<std::vector<uint8_t>>();
    au->reserve(len + held_sei_.size());
    au->insert(au->end(), data, data + len);
    au->insert(au->end(), held_sei_.begin(), held_sei_.end());
    held_sei_.clear();
    target_.feed(au, it.pts);
}

bool DvrSink::has_keyframe(const uint8_t* au, size_t n) const { return keyframe_in(codec_, au, n); }
