#pragma once
// G.726 ADPCM decoder, 24 kbit/s (3 bits/sample, 8 kHz mono) - the format
// the stock air unit sends when audio is enabled (fmt 3,
// G726_8K_16BIT_24kbps_MONO). Written from ITU-T Rec. G.726 section 4.2
// (the precise fixed-point specification); each sub-block below follows
// the Recommendation's equations with its unsigned wrap-around arithmetic,
// so the state tracks a conforming encoder exactly. Only the 24 kbit/s
// tables are carried. No synchronous coding adjustment / G.711 output:
// the reconstructed uniform PCM is returned directly (14-bit range,
// scaled to int16 by <<2, as ffmpeg's g726 decoder presents it).
//
// Bit packing is the AV_CODEC_ID_ADPCM_G726LE convention: codes are
// packed LSB-first, continuously across byte boundaries, so 512
// samples are exactly 192 bytes. The stock ground program decodes
// fmt 3 with exactly that codec id (0x11023, bit_rate 24000,
// sample_rate 8000 in audio_g726dec_init / g726_decoder_init,
// ar_ldy_gnd stock 18.21.17); the MSB-first (non-LE) unpacking used
// through r57 turned the r57 hardware recording into pure noise
// (1090 fmt3 packets, sound present but unintelligible), while an
// ffmpeg adpcm_g726le 24 kbit/s vector decodes to the source tone
// only under LSB-first unpacking (SNR +7.7 dB vs -20 dB MSB-first).
#include <cstddef>
#include <cstdint>

namespace dvr {

class G726Decoder24k {
public:
    G726Decoder24k() { reset(); }
    void reset() {
        yu_ = 544;          // delayed fast scale factor (reset value)
        yl_ = 34816;        // delayed slow scale factor
        dms_ = dml_ = ap_ = 0;
        a1_ = a2_ = 0;
        for (auto& b : b_) b = 0;
        pk1_ = pk2_ = 0;
        for (auto& d : dq_) d = 32;   // float11 zero (mantissa 1<<5)
        sr1_ = sr2_ = 32;
        td_ = 0;
    }
    // One 3-bit code -> one PCM sample (int16 range).
    int16_t decode_code(unsigned code);
    // Packed bytes -> samples; returns the sample count (bytes*8/3,
    // trailing partial bits dropped). `out` must hold that many.
    size_t decode(const uint8_t* data, size_t bytes, int16_t* out) {
        size_t n = 0;
        unsigned acc = 0;
        int bits = 0;
        for (size_t i = 0; i < bytes; i++) {
            acc |= unsigned(data[i]) << bits;   // G726LE: LSB-first
            bits += 8;
            while (bits >= 3) {
                out[n++] = decode_code(acc & 7u);
                acc >>= 3;
                bits -= 3;
            }
        }
        return n;
    }

private:
    uint32_t yu_, yl_, dms_, dml_, ap_;
    uint32_t a1_, a2_, b_[6];
    uint32_t pk1_, pk2_;
    uint32_t dq_[6];        // dq_[0] = DQ1 (delay 1) .. dq_[5] = DQ6
    uint32_t sr1_, sr2_;    // float11 reconstructed signal, delays 1/2
    uint32_t td_;
};

namespace g726_detail {
// The Recommendation's sub-blocks, on the unsigned bit patterns it
// specifies. Names keep the Recommendation's where it helps checking.
inline uint32_t exp_of(uint32_t mag) {          // the Recommendation's EXP:
    uint32_t e = mag ? 1 : 0;                   // 14 for 8192..16383, 1 for 1,
    while (mag >>= 1) e++;                      // 0 for 0 (floor(log2)+1)
    return e;
}
// FLOAT: signed magnitude (sign, mag) -> 11-bit float (sign, 4e, 6m).
inline uint32_t float11(uint32_t sign, uint32_t mag) {
    const uint32_t exp = exp_of(mag);
    const uint32_t mant = mag == 0 ? (1u << 5) : ((mag << 6) >> exp) & 63u;
    return (sign << 10) + (exp << 6) + mant;
}
// FMULT: predictor coefficient (16-bit TC, Q14) times a float11 sample.
inline uint32_t fmult(uint32_t an, uint32_t srn) {
    const uint32_t ans = an >> 15;
    const uint32_t anmag = ans == 0 ? (an >> 2) : ((16384u - (an >> 2)) & 8191u);
    const uint32_t anexp = exp_of(anmag);
    const uint32_t anmant = anmag == 0 ? (1u << 5) : ((anmag << 6) >> anexp) & 63u;
    const uint32_t srns = srn >> 10, srnexp = (srn >> 6) & 15u, srnmant = srn & 63u;
    const uint32_t ws = srns ^ ans;
    const uint32_t wexp = srnexp + anexp;
    const uint32_t wmant = ((srnmant * anmant) + 48) >> 4;
    const uint32_t wmag = wexp <= 26 ? ((wmant << 7) >> (26 - wexp))
                                     : (((wmant << 7) << (wexp - 26)) & 32767u);
    return ws == 0 ? wmag : ((65536u - wmag) & 65535u);
}
}  // namespace g726_detail

inline int16_t G726Decoder24k::decode_code(unsigned code) {
    using namespace g726_detail;
    const uint32_t i = code & 7u;
    // Adaptation speed limit (LIMA) and scale factor mix (MIX).
    const uint32_t al = ap_ >= 256 ? 64u : (ap_ >> 2);
    uint32_t y;
    {
        const uint32_t dif = (yu_ + 16384u - (yl_ >> 6)) & 16383u;
        const uint32_t difs = dif >> 13;
        const uint32_t difm = difs == 0 ? dif : ((16384u - dif) & 8191u);
        const uint32_t prodm = (difm * al) >> 6;
        const uint32_t prod = difs == 0 ? prodm : ((16384u - prodm) & 16383u);
        y = ((yl_ >> 6) + prod) & 8191u;
    }
    // Signal estimate (ACCUM): sixth-order part SEZ, whole SE.
    const uint32_t wa1 = fmult(a1_, sr1_);
    const uint32_t wa2 = fmult(a2_, sr2_);
    uint32_t sezi = 0;
    for (int n = 0; n < 6; n++) sezi = (sezi + fmult(b_[n], dq_[n])) & 65535u;
    const uint32_t sei = (((sezi + wa2) & 65535u) + wa1) & 65535u;
    const int32_t sez = (int32_t)(int16_t)sezi >> 1;
    const int32_t se = (int32_t)(int16_t)sei >> 1;
    // Inverse adaptive quantizer (RECONST + ADDA + ANTILOG), 24 kbit/s.
    static const uint16_t kDqln[8] = {2048, 135, 273, 373, 373, 273, 135, 2048};
    const uint32_t dqs = i >> 2;
    const uint32_t dql = (kDqln[i] + (y >> 2)) & 4095u;
    uint32_t dqmag = 0;
    if ((dql >> 11) == 0) {
        const uint32_t dex = (dql >> 7) & 15u, dmn = dql & 127u;
        dqmag = (((128u + dmn) << 7) >> (14 - dex));
    }
    const int32_t dq = dqs ? -(int32_t)dqmag : (int32_t)dqmag;
    // Reconstructed signal (ADDB) and its sign against SEZ (ADDC).
    const uint32_t sr = (uint32_t)(dq + se) & 65535u;
    const uint32_t dqsez = (uint32_t)(dq + sez) & 65535u;
    const uint32_t pk0 = dqsez >> 15;
    const uint32_t sigpk = dqsez == 0 ? 1u : 0u;
    // Second-order predictor update (UPA1, UPA2, LIMC, LIMD).
    uint32_t a1t, a2t;
    {
        const uint32_t pks = pk0 ^ pk1_;
        const uint32_t uga1 = sigpk ? 0u : (pks == 0 ? 192u : 65344u);
        const uint32_t a1s = a1_ >> 15;
        const uint32_t ula1 = a1s == 0 ? ((65536u - (a1_ >> 8)) & 65535u)
                                       : ((65536u - ((a1_ >> 8) + 65280u)) & 65535u);
        a1t = (a1_ + ((uga1 + ula1) & 65535u)) & 65535u;
    }
    {
        const uint32_t pks1 = pk0 ^ pk1_, pks2 = pk0 ^ pk2_;
        const uint32_t uga2a = pks2 == 0 ? 16384u : 114688u;
        uint32_t fa1;
        if ((a1_ >> 15) == 0) fa1 = (a1_ <= 8191 ? a1_ : 8191u) << 2;
        else fa1 = a1_ >= 57345 ? ((a1_ << 2) & 131071u) : (24577u << 2);
        const uint32_t fa = pks1 == 1 ? fa1 : ((131072u - fa1) & 131071u);
        const uint32_t uga2b = (uga2a + fa) & 131071u;
        const uint32_t uga2s = uga2b >> 16;
        const uint32_t uga2 = sigpk ? 0u
                                    : (uga2s == 0 ? (uga2b >> 7) : ((uga2b >> 7) + 64512u));
        const uint32_t a2s = a2_ >> 15;
        const uint32_t ula2 = a2s == 0 ? ((65536u - (a2_ >> 7)) & 65535u)
                                       : ((65536u - ((a2_ >> 7) + 65024u)) & 65535u);
        a2t = (a2_ + ((uga2 + ula2) & 65535u)) & 65535u;
    }
    uint32_t a2p, a1p;
    if (a2t >= 32768u && a2t <= 53248u) a2p = 53248u;        // LIMC: -0.75
    else if (a2t >= 12288u && a2t <= 32767u) a2p = 12288u;   //       +0.75
    else a2p = a2t;
    {
        const uint32_t a1ul = (15360u + 65536u - a2p) & 65535u;
        const uint32_t a1ll = (a2p + 65536u - 15360u) & 65535u;
        if (a1t >= 32768u && a1t <= a1ll) a1p = a1ll;        // LIMD
        else if (a1ul <= a1t && a1t <= 32767u) a1p = a1ul;
        else a1p = a1t;
    }
    // Sixth-order predictor update (XOR + UPB, leak 1/256 below 40k).
    uint32_t bp[6];
    for (int n = 0; n < 6; n++) {
        const uint32_t un = dqs ^ (dq_[n] >> 10);
        const uint32_t ugb = dqmag == 0 ? 0u : (un == 0 ? 128u : 65408u);
        const uint32_t bns = b_[n] >> 15;
        const uint32_t ulb = bns == 0 ? ((65536u - (b_[n] >> 8)) & 65535u)
                                      : ((65536u - ((b_[n] >> 8) + 65280u)) & 65535u);
        bp[n] = (b_[n] + ((ugb + ulb) & 65535u)) & 65535u;
    }
    // Tone and transition detector (TONE, TRANS).
    const uint32_t tdp = (a2p >= 32768u && a2p < 53760u) ? 1u : 0u;
    uint32_t tr;
    {
        const uint32_t ylint = yl_ >> 15, ylfrac = (yl_ >> 10) & 31u;
        const uint32_t thr1 = (32u + ylfrac) << ylint;
        const uint32_t thr2 = ylint > 8 ? (31u << 9) : thr1;   // 15-bit SM DQ
        const uint32_t dqthr = (thr2 + (thr2 >> 1)) >> 1;
        tr = (dqmag > dqthr && td_ == 1) ? 1u : 0u;
    }
    // Adaptation speed control (FUNCTF, FILTA, FILTB, SUBTC, FILTC).
    static const uint8_t kFi[8] = {0, 1, 2, 7, 7, 2, 1, 0};
    const uint32_t fi = kFi[i];
    uint32_t dmsp, dmlp, app;
    {
        const uint32_t dif = ((fi << 9) + 8192u - dms_) & 8191u;
        const uint32_t difsx = (dif >> 12) == 0 ? (dif >> 5) : ((dif >> 5) + 3840u);
        dmsp = (difsx + dms_) & 4095u;
    }
    {
        const uint32_t dif = ((fi << 11) + 32768u - dml_) & 32767u;
        const uint32_t difsx = (dif >> 14) == 0 ? (dif >> 7) : ((dif >> 7) + 16128u);
        dmlp = (difsx + dml_) & 16383u;
    }
    {
        const uint32_t dif = ((dmsp << 2) + 32768u - dmlp) & 32767u;
        const uint32_t difm = (dif >> 14) == 0 ? dif : ((32768u - dif) & 16383u);
        const uint32_t ax = (y >= 1536u && difm < (dmlp >> 3) && tdp == 0) ? 0u : 1u;
        const uint32_t fdif = ((ax << 9) + 2048u - ap_) & 2047u;
        const uint32_t difsx = (fdif >> 10) == 0 ? (fdif >> 4) : ((fdif >> 4) + 896u);
        app = (difsx + ap_) & 1023u;
    }
    // Quantizer scale factor adaptation (FUNCTW, FILTD, LIMB, FILTE).
    static const int16_t kWi[8] = {-4, 30, 137, 582, 582, 137, 30, -4};
    const uint32_t wi = (uint32_t)(kWi[i] & 4095);
    uint32_t yup, ylp;
    {
        const uint32_t dif = ((wi << 5) + 131072u - y) & 131071u;
        const uint32_t difsx = (dif >> 16) == 0 ? (dif >> 5) : ((dif >> 5) + 4096u);
        const uint32_t yut = (y + difsx) & 8191u;
        const uint32_t geul = ((yut + 11264u) & 16383u) >> 13;
        const uint32_t gell = ((yut + 15840u) & 16383u) >> 13;
        yup = gell == 1 ? 544u : (geul == 0 ? 5120u : yut);   // LIMB 1.06..10.00
    }
    {
        const uint32_t dif = (yup + ((1048576u - yl_) >> 6)) & 16383u;
        const uint32_t difsx = (dif >> 13) == 0 ? dif : (dif + 507904u);
        ylp = (yl_ + difsx) & 524287u;
    }
    // Delays, with the transition trigger (TRIGB / TRIGA) applied.
    yu_ = yup;
    yl_ = ylp;
    dms_ = dmsp;
    dml_ = dmlp;
    ap_ = tr ? 256u : app;
    a1_ = tr ? 0u : a1p;
    a2_ = tr ? 0u : a2p;
    for (int n = 0; n < 6; n++) b_[n] = tr ? 0u : bp[n];
    td_ = tr ? 0u : tdp;
    pk2_ = pk1_;
    pk1_ = pk0;
    for (int n = 5; n > 0; n--) dq_[n] = dq_[n - 1];
    dq_[0] = float11(dqs, dqmag);                              // FLOATA
    sr2_ = sr1_;
    {
        const uint32_t srs = sr >> 15;
        const uint32_t mag = srs == 0 ? sr : ((65536u - sr) & 32767u);
        sr1_ = float11(srs, mag);                              // FLOATB
    }
    int32_t pcm = (int32_t)(int16_t)sr << 2;
    if (pcm > 32767) pcm = 32767;
    if (pcm < -32768) pcm = -32768;
    return (int16_t)pcm;
}

}  // namespace dvr
