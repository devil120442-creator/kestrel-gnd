#include "dvr/rec_tracks.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "system/recorded_telemetry.hpp"
#include "third_party/nlohmann/json.hpp"

namespace dvr::rec {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kG = 9.80665;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint64_t rd64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

void put_be(std::vector<uint8_t>& o, uint64_t v, int bytes) {
    for (int i = bytes - 1; i >= 0; i--) o.push_back((uint8_t)(v >> (8 * i)));
}

// GPMF KLV: 4-char key, type, struct size, repeat (BE16), data padded to 4.
void klv(std::vector<uint8_t>& o, const char* key, char type, uint8_t size, uint16_t repeat, const uint8_t* data,
         size_t n) {
    o.insert(o.end(), key, key + 4);
    o.push_back((uint8_t)type);
    o.push_back(size);
    put_be(o, repeat, 2);
    o.insert(o.end(), data, data + n);
    while (n % 4) { o.push_back(0); n++; }
}
void klv_str(std::vector<uint8_t>& o, const char* key, const std::string& s) {
    klv(o, key, 'c', (uint8_t)s.size(), 1, (const uint8_t*)s.data(), s.size());
}
void klv_nest(std::vector<uint8_t>& o, const char* key, const std::vector<uint8_t>& body) {
    klv(o, key, 0, 1, (uint16_t)body.size(), body.data(), body.size());
}

int16_t clamp16(double v) {
    const double r = std::round(v);
    return (int16_t)std::max(-32768.0, std::min(32767.0, r));
}

}  // namespace

// ---- the IMU SEI ------------------------------------------------------------------------

bool parse_imu_sei(const uint8_t* nal, size_t len, std::vector<ImuMsg>& out) {
    if (len < 2 + 3) return false;
    const int type = (nal[0] >> 1) & 0x3f;
    if (type != 39 && type != 40) return false;
    std::vector<uint8_t> rb;
    rb.reserve(len);
    int zeros = 0;
    for (size_t i = 2; i < len; i++) {                 // emulation prevention out
        const uint8_t c = nal[i];
        if (zeros >= 2 && c == 3) { zeros = 0; continue; }
        rb.push_back(c);
        zeros = c == 0 ? zeros + 1 : 0;
    }
    size_t i = 0;
    bool ours = false;
    while (i + 2 <= rb.size() && rb[i] != 0x80) {
        unsigned pt = 0, ps = 0;
        while (i < rb.size() && rb[i] == 0xff) { pt += 255; i++; }
        if (i >= rb.size()) break;
        pt += rb[i++];
        while (i < rb.size() && rb[i] == 0xff) { ps += 255; i++; }
        if (i >= rb.size()) break;
        ps += rb[i++];
        if (i + ps > rb.size()) break;
        const uint8_t* p = rb.data() + i;
        i += ps;
        if (pt != 5 || ps < 42 || memcmp(p, kImuUuid, 16) != 0 || p[16] != 1) continue;
        const unsigned n = rd16(p + 36);
        if (42 + 14 * (size_t)n > ps) continue;
        ImuMsg m;
        m.pts_us = rd64(p + 20);
        m.t0_us = rd64(p + 28);
        m.gyro_lsb = rd16(p + 38) / 10.0;
        m.accel_lsb = rd16(p + 40);
        if (m.gyro_lsb <= 0 || m.accel_lsb <= 0) continue;
        m.s.resize(n);
        for (unsigned k = 0; k < n; k++) {
            const uint8_t* s = p + 42 + 14 * k;
            m.s[k].dt_us = rd16(s);
            for (int a = 0; a < 3; a++) m.s[k].g[a] = (int16_t)rd16(s + 2 + 2 * a);
            for (int a = 0; a < 3; a++) m.s[k].a[a] = (int16_t)rd16(s + 8 + 2 * a);
        }
        out.push_back(std::move(m));
        ours = true;
    }
    return ours;
}

bool strip_imu_sei(const uint8_t* au, size_t n, std::vector<uint8_t>& out, std::vector<ImuMsg>& msgs) {
    out.clear();
    // Most pictures carry none: the UUID's bytes are not there at all (no
    // emulation prevention can fall inside its ASCII).
    if (n < 16 || !memmem(au, n, kImuUuid, 16)) return false;
    // The NAL units, between start codes.
    std::vector<std::pair<size_t, size_t>> nals;   // [begin, end) of each, start code excluded
    size_t i = 0, cur = SIZE_MAX;
    while (i + 3 <= n) {
        if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) {
            if (cur != SIZE_MAX) {
                size_t e = i;
                while (e > cur && au[e - 1] == 0) e--;   // a 4-byte start code's leading zero, trailing zeros
                nals.push_back({cur, e});
            }
            i += 3;
            cur = i;
            continue;
        }
        i++;
    }
    if (cur == SIZE_MAX) return false;
    nals.push_back({cur, n});
    bool stripped = false;
    for (const auto& r : nals) {
        const uint8_t* nal = au + r.first;
        const size_t len = r.second - r.first;
        if (len >= 2 && ((nal[0] >> 1) & 0x3f) == 40 && memmem(nal, len, kImuUuid, 16) &&
            parse_imu_sei(nal, len, msgs)) {
            stripped = true;
            continue;
        }
        static const uint8_t sc[4] = {0, 0, 0, 1};
        out.insert(out.end(), sc, sc + 4);
        out.insert(out.end(), nal, nal + len);
    }
    if (!stripped) out.clear();
    return stripped;
}

bool strip_trailing_imu_sei(const uint8_t* au, size_t& n, std::vector<ImuMsg>& msgs) {
    size_t end = n;
    bool stripped = false;
    for (;;) {
        // The last start code, within an SEI's reach of the end (the
        // recorder takes none past 4 KB).
        const size_t floor = end > 8192 ? end - 8192 : 0;
        size_t sc = SIZE_MAX;
        for (size_t i = end >= 3 ? end - 3 : 0; i + 3 <= end && i >= floor; --i) {
            if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) { sc = i; break; }
            if (i == 0) break;
        }
        if (sc == SIZE_MAX || sc == 0) break;
        const uint8_t* nal = au + sc + 3;
        size_t len = end - (sc + 3);
        while (len && nal[len - 1] == 0) len--;
        const size_t before = msgs.size();
        if (len < 2 || ((nal[0] >> 1) & 0x3f) != 40 || !memmem(nal, len, kImuUuid, 16) || !parse_imu_sei(nal, len, msgs)) {
            msgs.resize(before);
            break;
        }
        stripped = true;
        end = sc;
        while (end && au[end - 1] == 0) end--;   // a 4-byte start code's leading zero
    }
    if (stripped) n = end;
    return stripped;
}

// ---- GPMF ---------------------------------------------------------------------------------

std::vector<uint8_t> gpmf_sample(uint64_t stmp_us, uint32_t tsmp_g, uint32_t tsmp_a,
                                 const std::vector<std::array<int16_t, 3>>& gyro,
                                 const std::vector<std::array<int16_t, 3>>& accel) {
    auto strm = [&](const char* name, const char* unit, int scal, const char* key, uint32_t tsmp,
                    const std::vector<std::array<int16_t, 3>>& rows) {
        std::vector<uint8_t> b, v;
        put_be(v, stmp_us, 8);
        klv(b, "STMP", 'J', 8, 1, v.data(), 8);
        v.clear(); put_be(v, tsmp, 4);
        klv(b, "TSMP", 'L', 4, 1, v.data(), 4);
        klv_str(b, "STNM", name);
        klv_str(b, "SIUN", unit);
        v.clear(); put_be(v, (uint16_t)scal, 2);
        klv(b, "SCAL", 's', 2, 1, v.data(), 2);
        v.clear();
        for (const auto& r : rows)
            for (int a = 0; a < 3; a++) put_be(v, (uint16_t)r[a], 2);
        klv(b, key, 's', 6, (uint16_t)rows.size(), v.data(), v.size());
        return b;
    };
    std::vector<uint8_t> body, v;
    put_be(v, 1, 4);
    klv(body, "DVID", 'L', 4, 1, v.data(), 4);
    klv_str(body, "DVNM", "fpvOS kestrel-air");
    klv_nest(body, "STRM", strm("Gyroscope (x right, y down, z forward)", "rad/s", kGyroScal, "GYRO", tsmp_g, gyro));
    klv_nest(body, "STRM", strm("Accelerometer (x right, y down, z forward)", "m/s\xb2", kAccelScal, "ACCL", tsmp_a,
                                accel));
    std::vector<uint8_t> out;
    klv_nest(out, "DEVC", body);
    return out;
}

// ---- track 2 ------------------------------------------------------------------------------

void GyroTrack::reset() {
    const int angle = angle_;
    *this = GyroTrack();
    angle_ = angle;
}

void GyroTrack::add(const std::vector<ImuMsg>& msgs, uint64_t pic_t) {
    const double pic_us = pic_t * 1e6 / 90000.0;
    for (const ImuMsg& m : msgs) {
        seen_ = true;
        if (pairs_.empty() || pairs_.back().first != m.pts_us) pairs_.push_back({m.pts_us, pic_us});
        for (const auto& s : m.s) {
            Raw r;
            r.t_air = m.t0_us + s.dt_us;
            double g[3], a[3];
            for (int k = 0; k < 3; k++) {
                g[k] = s.g[k] / m.gyro_lsb * kPi / 180.0;
                a[k] = s.a[k] / m.accel_lsb * kG;
            }
            // The camera's axes (motion/imu_stream.cpp): x' = -x, y' = y, z' = -z;
            // camera angle 180 turns x and y again.
            const double sx = angle_ == 180 ? 1 : -1, sy = angle_ == 180 ? -1 : 1;
            r.g[0] = sx * g[0]; r.g[1] = sy * g[1]; r.g[2] = -g[2];
            r.a[0] = sx * a[0]; r.a[1] = sy * a[1]; r.a[2] = -a[2];
            pending_.push_back(r);
        }
    }
    // The pairs of the last ~10 s; the line fitted again every second.
    while (!pairs_.empty() && pairs_.back().second - pairs_.front().second > 10e6) pairs_.pop_front();
    if (!fit_ || pic_us >= refit_at_us_) {
        refit();
        refit_at_us_ = pic_us + 1e6;
    }
}

void GyroTrack::refit() {
    if (pairs_.size() < 2) return;
    const double x0 = (double)pairs_.front().first;
    double mx = 0, my = 0;
    for (const auto& p : pairs_) { mx += p.first - x0; my += p.second; }
    mx /= pairs_.size();
    my /= pairs_.size();
    double sxx = 0, sxy = 0;
    for (const auto& p : pairs_) {
        const double dx = p.first - x0 - mx;
        sxx += dx * dx;
        sxy += dx * (p.second - my);
    }
    if (sxx <= 0) return;
    b_ = sxy / sxx;
    x0_ = x0;
    a_ = my - b_ * mx;           // MP4 us = a_ + b_ * (air - x0_)
    fit_ = true;
}

double GyroTrack::map_us(uint64_t t_air) const {
    if (fit_) return a_ + b_ * ((double)t_air - x0_);
    if (!pairs_.empty()) return pairs_.back().second + ((double)t_air - (double)pairs_.back().first);
    return 0;
}

bool GyroTrack::take(uint64_t video_t, bool final, std::vector<uint8_t>& out, uint64_t& start, int& dur) {
    const uint64_t sec = 90000;
    uint64_t end = next_start_ + sec;
    if (final) {
        if (next_start_ >= video_t) return false;
        end = std::min(end, video_t);
    } else if (video_t < end + sec / 2) {
        return false;
    }
    if (!seen_) {                // nothing to say yet: no sample, the track starts with the first
        next_start_ = end;
        return false;
    }
    const double lo = next_start_ * 1e6 / 90000.0, hi = end * 1e6 / 90000.0;
    std::vector<std::pair<double, size_t>> rows;
    std::vector<Raw> keep;
    for (size_t i = 0; i < pending_.size(); i++) {
        const double t = map_us(pending_[i].t_air);
        if (t >= hi) keep.push_back(pending_[i]);
        else rows.push_back({t, i});     // (before lo: the fit moved it back over the edge - kept, here)
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    std::vector<std::array<int16_t, 3>> g, a;
    for (const auto& r : rows) {
        const Raw& s = pending_[r.second];
        g.push_back({clamp16(s.g[0] * kGyroScal), clamp16(s.g[1] * kGyroScal), clamp16(s.g[2] * kGyroScal)});
        a.push_back({clamp16(s.a[0] * kAccelScal), clamp16(s.a[1] * kAccelScal), clamp16(s.a[2] * kAccelScal)});
    }
    tsmp_ += rows.size();
    const uint64_t stmp = rows.empty() ? (uint64_t)lo : (uint64_t)std::max(lo, rows.front().first);
    out = gpmf_sample(stmp, (uint32_t)tsmp_, (uint32_t)tsmp_, g, a);
    start = next_start_;
    dur = (int)(end - next_start_);
    next_start_ = end;
    pending_.swap(keep);
    return true;
}

// ---- track 4 ------------------------------------------------------------------------------

void MetaJson::reset() { *this = MetaJson(); }

void MetaJson::readings(uint64_t t, const media::TelemetrySample& s) { readings(t, s.values, s.text); }

void MetaJson::readings(uint64_t t, const std::map<std::string, double>& values,
                        const std::map<std::string, std::string>& text) {
    auto skip = [](const std::string& k) { return k.compare(0, 4, "imu.") == 0 || k.compare(0, 7, "motion.") == 0; };
    bool any = false;
    for (const auto& kv : values) {
        if (skip(kv.first) || !std::isfinite(kv.second)) continue;
        auto it = values_.find(kv.first);
        if (it != values_.end() && it->second == kv.second) continue;
        values_[kv.first] = kv.second;
        changed_values_[kv.first] = kv.second;
        any = true;
    }
    for (const auto& kv : text) {
        auto it = text_.find(kv.first);
        if (it != text_.end() && it->second == kv.second) continue;
        text_[kv.first] = kv.second;
        changed_text_[kv.first] = kv.second;
        any = true;
    }
    if (any && !pending_) { pending_ = true; first_change_ = t; }
}

void MetaJson::msp(uint64_t t_us, uint16_t cmd, const uint8_t* p, size_t n) {
    // A second's worth at most between samples: a chatty FC must not fill the card.
    if (msp_.size() + 2 * n + 32 > 64 * 1024) { msp_dropped_++; return; }
    char head[48];
    snprintf(head, sizeof head, "%s[%llu,%u,\"", msp_n_ ? "," : "", (unsigned long long)t_us, (unsigned)cmd);
    msp_ += head;
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { msp_ += hx[p[i] >> 4]; msp_ += hx[p[i] & 15]; }
    msp_ += "\"]";
    msp_n_++;
    if (!pending_) { pending_ = true; first_change_ = (uint64_t)(t_us * 90000 / 1000000); }
}

bool MetaJson::take(uint64_t now, std::string& out, uint64_t& t, uint64_t limit) {
    if (!pending_) return false;
    uint64_t at = first_change_;
    if (emitted_ && at < last_emit_ + kMinGap) at = last_emit_ + kMinGap;
    if (now <= at) return false;     // what comes at `at` itself is in it too
    if (at > limit) at = std::max(limit, emitted_ ? last_emit_ + 1 : 0);
    nlohmann::json j = nlohmann::json::object();
    for (const auto& kv : changed_values_) j[kv.first] = kv.second;
    if (!changed_text_.empty()) {
        nlohmann::json tx = nlohmann::json::object();
        for (const auto& kv : changed_text_) tx[kv.first] = kv.second;
        j["text"] = tx;
    }
    out = j.dump();
    if (msp_n_) {
        out.pop_back();          // the object's closing brace: the msp array goes in as it is
        out += out.size() > 1 ? ",\"msp\":[" : "\"msp\":[";
        out += msp_;
        out += "]}";
    }
    t = at;
    last_emit_ = at;
    emitted_ = true;
    pending_ = false;
    changed_values_.clear();
    changed_text_.clear();
    msp_.clear();
    msp_n_ = 0;
    return true;
}

}  // namespace dvr::rec
