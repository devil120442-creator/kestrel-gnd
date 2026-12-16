#include "dvr/aac_encoder.hpp"

#include <cstdio>
#include <cstring>

#ifdef KESTREL_HAVE_VO_AACENC
extern "C" {
#include <vo-aacenc/voAAC.h>
#include <vo-aacenc/cmnMemory.h>
}
#endif

namespace dvr {

#ifdef KESTREL_HAVE_VO_AACENC
struct AacEncoder::Impl {
    VO_AUDIO_CODECAPI api{};
    VO_MEM_OPERATOR mem{};
    VO_CODEC_INIT_USERDATA user{};
};

AacEncoder::AacEncoder() : impl_(new Impl) {
    voGetAACEncAPI(&impl_->api);
    impl_->mem.Alloc = cmnMemAlloc;
    impl_->mem.Copy = cmnMemCopy;
    impl_->mem.Free = cmnMemFree;
    impl_->mem.Set = cmnMemSet;
    impl_->mem.Check = cmnMemCheck;
    impl_->user.memflag = VO_IMF_USERMEMOPERATOR;
    impl_->user.memData = &impl_->mem;
    VO_HANDLE handle = nullptr;
    if (impl_->api.Init(&handle, VO_AUDIO_CodingAAC, &impl_->user) != VO_ERR_NONE || !handle) {
        printf("DVR: AAC encoder init failed\n");
        return;
    }
    AACENC_PARAM params{};
    params.sampleRate = kSampleRate;
    params.bitRate = kBitrate;
    params.nChannels = kChannels;
    params.adtsUsed = 0;   // raw frames for the MP4 muxer
    if (impl_->api.SetParam(handle, VO_PID_AAC_ENCPARAM, &params) != VO_ERR_NONE) {
        printf("DVR: AAC encoder parameters rejected (%d Hz %d ch %d bps)\n",
               kSampleRate, kChannels, kBitrate);
        impl_->api.Uninit(handle);
        return;
    }
    handle_ = handle;
}

AacEncoder::~AacEncoder() {
    if (handle_) impl_->api.Uninit((VO_HANDLE)handle_);
    delete impl_;
}

bool AacEncoder::encode(const int16_t* pcm, std::vector<uint8_t>& out) {
    out.clear();
    if (!handle_) return false;
    // vo-aacenc takes its input as bytes and may keep a remainder; feed
    // exactly one frame and take the one frame it produces.
    VO_CODECBUFFER input{}, output{};
    input.Buffer = (VO_PBYTE)const_cast<int16_t*>(pcm);
    input.Length = kFrameSamples * kChannels * (int)sizeof(int16_t);
    static thread_local uint8_t buf[8192];
    output.Buffer = buf;
    output.Length = (VO_U32)sizeof(buf);
    VO_AUDIO_OUTPUTINFO info{};
    if (impl_->api.SetInputData((VO_HANDLE)handle_, &input) != VO_ERR_NONE) return false;
    const VO_S32 rc = impl_->api.GetOutputData((VO_HANDLE)handle_, &output, &info);
    if (rc != VO_ERR_NONE || output.Length <= 0 || output.Length > (VO_U32)sizeof(buf))
        return false;
    out.assign(buf, buf + output.Length);
    return true;
}
#else
// No vo-aacenc in this build: ok() stays false, recordings are
// video-only (aac_encoder.hpp).
struct AacEncoder::Impl {};
AacEncoder::AacEncoder() = default;
AacEncoder::~AacEncoder() = default;
bool AacEncoder::encode(const int16_t*, std::vector<uint8_t>& out) {
    out.clear();
    return false;
}
#endif

}  // namespace dvr
