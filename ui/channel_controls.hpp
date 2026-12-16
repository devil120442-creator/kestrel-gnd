#pragma once
// RADIO > Channel: the radio's scan as the channel page shows it, each
// channel judged by the region's rules, and what OK on a channel does.
#include "ui/backend_state.hpp"
#include "ui/channel_page.hpp"
#include "region/rule_label.hpp"
#include "region/zones.hpp"
#include "system/gnd/radio.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <stdexcept>

namespace kestrel_ui {
// Where the link is: the scan's working channel, else the radio's TX
// frequency (its RX one is a fixed gear value on this radio).
inline int channel_link_mhz(const gnd::ScanSample& scan,int tx_freq) {
    const int n=std::clamp(scan.chan_num,0,64);
    return scan.last_update_ms && scan.work_chan>=0 && scan.work_chan<n && scan.freq_mhz[scan.work_chan] ?
        scan.freq_mhz[scan.work_chan] : tx_freq;
}
// The page's state from the radio's scan, both receivers': `peak_dbm` each
// channel's 30 s peak by scan index (0: never measured), `link_mhz` where the
// link is, `hop` AUTO HOP asked for, `bw_mhz` the width channels are judged at
// (the link's), by the rules of the country set (SYSTEM > Time Zone).
// RADIO > Channel's state on every receiver: OK opens the channel page only
// with an air unit linked and a scan from the radio in the last 6 s.
inline void channel_row_state(ReceiverControl& control,bool connected,bool linked,bool fresh,bool has_channels) {
    control.enabled=connected && linked && fresh && has_channels;
    control.hint="ENTER：開啟";
    control.reason=fresh?"按 OK 開啟即時頻道掃描。":"等待無線電頻道掃描。";
    if(!connected || !linked) control.reason="連接天空端。";
    else if(!has_channels) control.reason="此無線電未提供頻道選擇。";
}
inline void fill_channels(ChannelState& result,const gnd::ScanSample& scan,const int* peak_dbm,bool fresh,
                          int link_mhz,int hop,int bw_mhz) {
    const int n=std::clamp(scan.chan_num,0,64);
    int auto_n=0;
    for(int i=0;i<n;++i) auto_n+=scan.usable[i]!=0;
    const int country=zones::selected_country();
    result.fresh=fresh; result.current_mhz=link_mhz; result.automatic=scan.auto_mode!=0;
    result.mode=channel_mode(scan.auto_mode!=0,auto_n,hop); result.auto_channels=auto_n;
    result.country=country; result.rules=zones::has_rules(country);
    result.country_name=country>=0?zones::country(country).name:"";
    result.country_code=country>=0?zones::country(country).code:"";
    result.readings.clear(); ++result.revision;
    for(int i=0;i<n;++i) {
        const int freq=scan.freq_mhz[i], power=scan.power_dbm[i];
        if(freq<4000 || freq>7000 || power>0 || power< -160) continue;
        const auto v=zones::judge(country,freq,bw_mhz,zones::licensed());
        // The VRX Pro channel page's words (region/rule_label.hpp).
        result.readings.push_back({freq,power,peak_dbm[i],v.state==zones::kAllowed || v.state==zones::kNoRules,
                                   zones::rule_label(v)});
    }
    std::sort(result.readings.begin(),result.readings.end(),[](const auto& a,const auto& b){return a.mhz<b.mhz;});
}
class ChannelControls {
public:
    explicit ChannelControls(gnd::Radio& radio) : radio_(radio) {}
    void update(BackendState& state,uint64_t now,bool open) {
        if(open!=open_) {radio_.scan_screen(open); open_=open;}
        gnd::ScanSample sample;
        while(radio_.take_scan(sample)) {
            scan_=sample;
            for(int i=0;i<std::clamp(sample.chan_num,0,64);++i) {
                const int freq=sample.freq_mhz[i], power=sample.power_dbm[i];
                auto& peak=peaks_[freq];
                gnd::hold_scan_peak(peak.first,peak.second,power,now);
            }
        }
        const auto radio=radio_.state();
        auto& control=state.controls["channel"]; control={}; control.known=true; control.action=true;
        const bool fresh=scan_.last_update_ms && now/1000>=scan_.last_update_ms && now/1000-scan_.last_update_ms<6000;
        // Where the link is and how it got there, as the VRX Pro's row says it.
        const int n=std::clamp(scan_.chan_num,0,64);
        int auto_n=0;
        for(int i=0;i<n;++i) auto_n+=scan_.usable[i]!=0;
        const int mode=channel_mode(scan_.auto_mode!=0,auto_n,radio.chan_hop);
        const int link=channel_link_mhz(scan_,radio.link.tx_freq);
        control.text=channel_row_text(link,mode);
        channel_row_state(control,state.service.connected,state.vrx.link_valid(now),fresh,radio.rf_caps&gnd::RF_CAP_CHAN);
        // Scan bars update at 14 Hz, numeric labels at a bounded rate in View.
        auto& result=state.channels;
        const int bw=std::max(1,int(std::lround(std::atof(gnd::bw_step_label(radio.link.bw_step)))));
        if(scan_.last_update_ms!=last_scan_ || result.fresh!=fresh || result.current_mhz!=link ||
           result.automatic!=(scan_.auto_mode!=0) || result.mode!=mode || result.auto_channels!=auto_n ||
           generation_!=zones::generation() || licensed_!=zones::licensed() || bw_!=bw) {
            int peaks[64]={};
            for(int i=0;i<n;++i) peaks[i]=peaks_[scan_.freq_mhz[i]].first;
            fill_channels(result,scan_,peaks,fresh,link,radio.chan_hop,bw);
            last_scan_=scan_.last_update_ms; generation_=zones::generation(); licensed_=zones::licensed(); bw_=bw;
        }
        channel_hop_control(state,control.enabled,control.reason);
    }
    // OK on the page (Controller::key, which leaves out what would change
    // nothing): kChannelAuto or a channel's MHz; or RADIO > Channel Hop. As the
    // VRX Pro does it: AUTO or AUTO HOP is saved and its pick made now, and
    // from a picked channel the ground searches again; a channel picked is
    // FIXED, saved, both ends moved (Channel Hop off with it).
    std::string apply(const std::string& id,int value,const BackendState& state) {
        const auto at=state.controls.find("channel");
        if(at==state.controls.end() || !at->second.enabled) throw std::runtime_error("頻道掃描不可用");
        // Channel Hop OFF on a picked channel: already off, the channel kept.
        if(id=="channel_hop" && !value && !state.channels.automatic) return "頻道跳轉關：鏈路留在其頻道";
        if(id=="channel_hop" || value<=0) {
            const bool hop=id=="channel_hop" && value!=0;
            if(!state.channels.auto_channels) throw std::runtime_error(channel_auto_text(state.channels));
            radio_.set_channel_auto(hop);
            if(!state.channels.automatic) radio_.search_channels();
            return hop?"頻道跳轉開：天空端自行跳轉":"AUTO：最安靜的允許頻道";
        }
        const auto& readings=state.channels.readings;
        if(std::none_of(readings.begin(),readings.end(),[&](const auto& c){return c.mhz==value;}))
            throw std::runtime_error("頻道已不在無線電掃描中");
        radio_.set_channel(value);
        return  "移動鏈路到 "+std::to_string(value)+" MHz";
    }
private:
    gnd::Radio& radio_; gnd::ScanSample scan_{};
    std::map<int,std::pair<int,uint64_t>> peaks_;
    uint64_t last_scan_=0;
    uint32_t generation_=0;
    bool open_=false,licensed_=false;
    int bw_=0;
};
} // namespace kestrel_ui
