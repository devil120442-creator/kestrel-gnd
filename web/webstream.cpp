#include "web/webstream.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>

#include "base/sd_log.hpp"
#include "base/time_util.h"
#include "dvr/dvr.hpp"         // also brings third_party/minimp4.h, which must be included once
#include "dvr/dvr_library.hpp"
#include "region/zones.hpp"
#include "system/gnd/radio.hpp"
#include "ui/hud_theme.hpp"
#include "httpd/server.hpp"

#include <dirent.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <condition_variable>
#include <set>
#include <thread>
#include <vector>
#include <algorithm>
#include <cmath>

// ---- the page ---------------------------------------------------------------
//
// Two tabs, dressed in the HUD's current theme (/api/theme) and the app's own
// face (Chakra Petch, served from the image):
//
//   LIVE     /stream.mp4 through Media Source Extensions, a small jitter
//            buffer behind live (?buffer=ms), held by nudging the playback
//            rate. Appends in 'sequence' mode; only runs while its tab is open.
//            Over the picture: a LIVE badge (amber catching up, grey
//            reconnecting) whose tap shows the numbers. A phone turned
//            sideways gets the picture alone.
//   GALLERY  the DVR folder (/api/recordings), newest first; PLAY opens a
//            recording in the page, SAVE downloads it (/dvr/<name>, ranges).
static const char kPage[] = R"HTML(<!doctype html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>fpvOS</title>
<style>
@font-face{font-family:Chakra;src:url(/font/ChakraPetch-Medium.ttf);font-weight:500}
@font-face{font-family:Chakra;src:url(/font/ChakraPetch-SemiBold.ttf);font-weight:600}
:root{--ground:#06202f;--text:#ffffff;--data:#00e5ff;--accent:#b3ff00;--quiet:#8c9eb3}
*{box-sizing:border-box}
html,body{margin:0;min-height:100%;background:var(--ground);color:var(--text);
  font:500 15px Chakra,-apple-system,system-ui,sans-serif;-webkit-text-size-adjust:100%}
header{position:sticky;top:0;z-index:5;display:flex;align-items:center;gap:12px;
  padding:10px 16px;padding-top:max(10px,env(safe-area-inset-top));background:var(--ground);
  border-bottom:1px solid color-mix(in srgb,var(--quiet) 25%,transparent)}
.brand{font-weight:600;font-size:22px;letter-spacing:.02em}
.brand b{color:var(--accent);font-weight:600}
nav{display:flex;gap:6px;margin-left:auto}
nav button{font:600 13px Chakra,system-ui;letter-spacing:.14em;padding:8px 14px;border-radius:8px;
  border:1px solid color-mix(in srgb,var(--quiet) 40%,transparent);background:none;color:var(--quiet)}
nav button.on{color:var(--ground);background:var(--accent);border-color:var(--accent)}
main{padding:14px 16px calc(24px + env(safe-area-inset-bottom))}
section{display:none}section.on{display:block}
.frame{position:relative;background:#000;border-radius:10px;overflow:hidden;aspect-ratio:16/9}
.frame video{width:100%;height:100%;object-fit:contain;display:block}
#b{position:absolute;left:50%;top:50%;transform:translate(-50%,-50%);display:none;padding:12px 22px;
  font:600 15px Chakra,system-ui;letter-spacing:.1em;border:0;border-radius:10px;background:var(--accent);color:var(--ground)}
#fs{position:absolute;right:10px;bottom:10px;width:40px;height:40px;padding:0;border:0;border-radius:8px;
  background:rgba(0,0,0,.55);color:#fff;cursor:pointer;display:flex;align-items:center;justify-content:center}
#fs svg{width:22px;height:22px;fill:none;stroke:currentColor;stroke-width:2.2;stroke-linecap:round}
.frame:fullscreen{border-radius:0;aspect-ratio:auto;width:100vw;height:100vh}
.frame:-webkit-full-screen{border-radius:0;aspect-ratio:auto;width:100vw;height:100vh}
[hidden]{display:none!important}
.ov{position:absolute;top:10px;left:max(10px,env(safe-area-inset-left));display:flex;gap:8px;align-items:center}
.pill{display:inline-flex;align-items:center;gap:7px;padding:6px 11px;border:0;border-radius:999px;
  background:rgba(0,0,0,.55);color:#fff;font:600 12px Chakra,system-ui;letter-spacing:.14em;cursor:pointer}
.pill i{width:8px;height:8px;border-radius:50%;background:var(--quiet)}
.pill.live i{background:var(--accent)}
.pill.behind i{background:#f2c94c}
.pill.wait i{animation:blink 1s infinite}
.pill.off i{background:#ff4d4d}
@keyframes blink{50%{opacity:.2}}
.det{position:absolute;bottom:10px;left:max(10px,env(safe-area-inset-left));right:62px;padding:6px 10px;
  border-radius:8px;background:rgba(0,0,0,.55);color:#fff;font-size:12px;line-height:1.4}
.msg{position:absolute;left:16px;right:16px;top:50%;transform:translateY(-50%);text-align:center;
  color:#fff;font-size:14px;line-height:1.4}
/* A phone on its side: the picture, edge to edge, nothing else. */
@media (orientation:landscape) and (max-height:540px){
  body.watching header,body.watching .tz{display:none}
  body.watching main{padding:0}
  body.watching .frame{border-radius:0;aspect-ratio:auto;width:100vw;height:100vh;height:100dvh}
}
.tz{margin-top:14px;display:flex;flex-wrap:wrap;align-items:center;gap:10px;color:var(--quiet);font-size:13px}
#list{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:14px}
.rec{border-radius:12px;overflow:hidden;background:color-mix(in srgb,var(--quiet) 12%,transparent)}
.shot{position:relative;aspect-ratio:16/9;background:color-mix(in srgb,var(--quiet) 18%,transparent)}
.thumb{display:block;width:100%;height:100%;object-fit:cover}
.thumb.play{cursor:pointer}
.badge{position:absolute;padding:3px 8px;border-radius:6px;background:rgba(0,0,0,.6);
  font:600 12px Chakra,system-ui;letter-spacing:.06em}
.badge.len{right:8px;bottom:8px}
.badge.rec-on{left:8px;top:8px;color:var(--accent)}
.info{display:flex;justify-content:space-between;align-items:baseline;gap:10px;padding:10px 12px 0}
.info .t{font-weight:600}
.info .m{color:var(--quiet);font-size:13px;white-space:nowrap}
.acts{display:flex;gap:8px;padding:10px 12px 12px}
.acts .btn{flex:1;text-align:center}
.btn{font:600 12px Chakra,system-ui;letter-spacing:.12em;padding:9px 12px;border-radius:8px;cursor:pointer;
  border:1px solid var(--accent);color:var(--accent);background:none;text-decoration:none;white-space:nowrap}
.btn.solid{background:var(--accent);color:var(--ground)}
.btn.quiet{border-color:color-mix(in srgb,var(--quiet) 60%,transparent);color:var(--quiet)}
.empty{grid-column:1/-1;color:var(--quiet);padding:40px 0;text-align:center}
#player{position:fixed;inset:0;z-index:10;display:none;flex-direction:column;justify-content:center;
  padding:16px;padding-top:max(16px,env(safe-area-inset-top));background:color-mix(in srgb,var(--ground) 94%,transparent)}
#player.on{display:flex}
#player .bar{display:flex;align-items:center;gap:10px;margin-bottom:12px}
#player .bar .t{flex:1;font-weight:600}
#pv{width:100%;max-height:78vh;background:#000;border-radius:10px}
</style></head><body>
<header><div class="brand">fpv<b>OS</b></div>
<nav><button id="tl" class="on">LIVE</button><button id="tg">GALLERY</button></nav></header>
<main>
<section id="live" class="on">
  <div class="frame"><video id="v" muted playsinline autoplay disableremoteplayback></video>
  <div class="msg" id="m"></div>
  <div class="ov"><button class="pill wait" id="lb" title="Show the numbers"><i></i><span id="lt">CONNECTING</span></button></div>
  <div class="det" id="s" hidden></div>
  <button id="b">TAP TO PLAY</button>
  <button id="fs" aria-label="Full screen" title="Full screen"><svg viewBox="0 0 24 24"><path id="fsi" d="M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5"/></svg></button></div>
  <div class="tz" id="tz"></div>
</section>
<section id="gallery"><div id="list"></div></section>
</main>
<div id="player"><div class="bar"><span class="t" id="pt"></span>
  <a class="btn" id="pd" download>SAVE</a><button class="btn solid" id="pc">CLOSE</button></div>
  <video id="pv" controls playsinline></video></div>
<script>
const $ = id => document.getElementById(id);
const params = new URLSearchParams(location.search);

// Dress the page in the HUD's current theme.
async function theme() {
  try {
    const t = await (await fetch('/api/theme', { cache: 'no-store' })).json();
    for (const k of ['ground', 'text', 'data', 'accent', 'quiet'])
      document.documentElement.style.setProperty('--' + k, t[k]);
  } catch (e) {}
}

// ---- live ---------------------------------------------------------------------
// Plays /stream.mp4 through Media Source Extensions, TARGET behind live
// (?buffer=ms), holding it by nudging the playback rate. It runs only while
// the Live tab is open: the stream takes most of what the goggle's WiFi can
// carry, and a recording playing in the gallery needs that room.
const live = (() => {
  const v = $('v'), s = $('s'), b = $('b');
  const TYPE = 'video/mp4; codecs="__CODEC__"';
  const MS = window.ManagedMediaSource || window.MediaSource;
  const RECOVER = params.get('recover') !== '0';
  const TARGET = Math.min(2000, Math.max(40, parseInt(params.get('buffer') || '250', 10) || 250)) / 1000;
  const say = t => { s.textContent = t; };          // the numbers, under a tap on the badge
  const msg = t => { $('m').textContent = t; };      // something to read over the picture
  const lb = $('lb'), lt = $('lt');
  const badge = (kind, text) => { lb.className = 'pill ' + kind; lt.textContent = text; };
  const store = (k, v) => { try { v === undefined ? localStorage.removeItem(k) : localStorage.setItem(k, v); } catch (e) {} };
  try { s.hidden = localStorage.getItem('fpvos-numbers') !== '1'; } catch (e) {}
  lb.onclick = () => { s.hidden = !s.hidden; store('fpvos-numbers', s.hidden ? undefined : '1'); };
  // ?debug=1: the player's state and events, into the goggle's log.
  const DEBUG = params.get('debug') === '1', T0 = performance.now();
  const plog = m => { if (DEBUG) fetch('/api/plog?m=' + encodeURIComponent(((performance.now() - T0) / 1000).toFixed(2) + ' ' + m), { cache: 'no-store' }).catch(() => {}); };
  if (DEBUG) for (const e of ['waiting', 'stalled', 'seeking', 'seeked', 'playing', 'pause', 'error', 'emptied', 'suspend'])
    v.addEventListener(e, () => plog('ev ' + e + ' ct ' + v.currentTime.toFixed(2) + ' rs ' + v.readyState));
  let session = 0, running = false, recoveries = 0, lastErr = '', teardown = () => {};
  b.onclick = () => { b.style.display = 'none'; v.play(); };
  // Full screen: the picture's frame (button included) where the browser can;
  // iPhone Safari only lets a video go full screen, through its own player.
  const frame = v.parentElement, fsi = $('fsi');
  const fsEl = () => document.fullscreenElement || document.webkitFullscreenElement;
  $('fs').onclick = () => {
    if (fsEl()) { (document.exitFullscreen || document.webkitExitFullscreen).call(document); return; }
    const go = frame.requestFullscreen || frame.webkitRequestFullscreen;
    if (go) {
      const r = go.call(frame);
      if (r && r.catch) r.catch(() => { if (v.webkitEnterFullscreen) v.webkitEnterFullscreen(); });
      try { screen.orientation.lock('landscape').catch(() => {}); } catch (e) {}
    } else if (v.webkitEnterFullscreen) {
      v.webkitEnterFullscreen();
    }
  };
  const fsIcon = () => fsi.setAttribute('d', fsEl() ? 'M9 4v5H4M20 9h-5V4M15 20v-5h5M4 15h5v5'
                                                    : 'M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5');
  document.addEventListener('fullscreenchange', fsIcon);
  document.addEventListener('webkitfullscreenchange', fsIcon);

  const quality = () => {
    const q = v.getVideoPlaybackQuality ? v.getVideoPlaybackQuality() : null;
    return q ? q.totalVideoFrames + ' decoded, ' + q.droppedVideoFrames + ' dropped' : '';
  };

  function open() {
    const id = ++session, alive = () => id === session && running;
    const ctl = new AbortController(), ms = new MS();
    let timer = 0, bytes = 0, t0 = performance.now();
    teardown = () => {
      clearInterval(timer); ctl.abort();
      try { v.removeAttribute('src'); v.load(); } catch (e) {}
    };
    const fail = why => {
      if (!alive()) return;
      session++; teardown();
      // Reconnect, which starts again at a keyframe: after a dropped connection
      // (WiFi) and after a decode error (a picture that never arrived) alike.
      // ?recover=0 stops at a decode error instead, to see it.
      if (!RECOVER && why !== 'stream ended') {
        badge('off', 'STOPPED');
        msg('Stopped: ' + why + (quality() ? ' (' + quality() + ')' : ''));
        return;
      }
      badge('wait', 'RECONNECTING');
      plog('reconnect after ' + why);
      recoveries++; lastErr = why;
      setTimeout(() => { if (running) open(); }, 300);
    };
    v.onerror = () => { const e = v.error; fail(e ? 'error ' + e.code + (e.message ? ': ' + e.message : '') : 'error'); };
    v.disableRemotePlayback = true;
    v.src = URL.createObjectURL(ms);
    if (DEBUG) for (const e of ['startstreaming', 'endstreaming', 'sourceclose', 'sourceended'])
      ms.addEventListener(e, () => plog('ms ' + e));
    ms.addEventListener('sourceopen', async () => {
      if (!alive()) return;
      const sb = ms.addSourceBuffer(TYPE);
      try { sb.mode = 'sequence'; } catch (e) {}
      const q = [];
      const pump = () => {
        if (!alive() || sb.updating || !q.length || ms.readyState !== 'open') return;
        try {
          // Played video is trimmed, but never the last 15 s: removing a
          // keyframe drops every picture up to the next one, and the goggle
          // sends one every 10 s (intra refresh has none of its own).
          if (v.buffered.length && v.currentTime - v.buffered.start(0) > 20) { sb.remove(0, v.currentTime - 15); return; }
          let n = 0; for (const c of q) n += c.length;
          const all = new Uint8Array(n); let o = 0;
          for (const c of q) { all.set(c, o); o += c.length; }
          q.length = 0;
          sb.appendBuffer(all);
        } catch (e) { fail('append ' + e.name); }
      };
      sb.addEventListener('updateend', pump);
      timer = setInterval(() => {
        if (!alive()) return;
        const dt = (performance.now() - t0) / 1000; t0 = performance.now();
        const mbps = (bytes * 8 / dt / 1e6).toFixed(1); bytes = 0;
        const rec = recoveries ? ' · recovered ' + recoveries + 'x (' + lastErr + ')' : '';
        if (!v.buffered.length) {
          if (!recoveries) badge('wait', 'CONNECTING');
          say('Waiting for a keyframe... ' + mbps + ' Mbps' + rec);
          return;
        }
        const end = v.buffered.end(v.buffered.length - 1), lag = end - v.currentTime;
        if (DEBUG) {
          let rg = ''; for (let i = 0; i < v.buffered.length; i++) rg += ' [' + v.buffered.start(i).toFixed(1) + '-' + v.buffered.end(i).toFixed(1) + ']';
          plog('st ct ' + v.currentTime.toFixed(2) + ' lag ' + lag.toFixed(2) + ' rate ' + v.playbackRate + ' rs ' + v.readyState +
               ' paused ' + v.paused + ' ' + mbps + 'Mbps ' + quality() + ' buf' + rg + (ms.streaming === undefined ? '' : ' streaming ' + ms.streaming));
        }
        // Far behind: jump (it lands between keyframes, which the browser
        // has to decode its way to - a visible stall); behind: catch up by
        // playing faster, which nobody notices for a moment.
        if (lag > TARGET + 4.0) { plog('jump to ' + (end - TARGET).toFixed(2)); v.currentTime = end - TARGET; v.playbackRate = 1; }
        else if (lag > TARGET + 0.6) v.playbackRate = 1.25;
        else if (lag > TARGET * 1.5) v.playbackRate = 1.05;
        else if (lag > TARGET * 1.15) v.playbackRate = 1.02;
        else if (lag < TARGET * 0.5) v.playbackRate = 0.95;
        else if (lag < TARGET * 0.85) v.playbackRate = 0.98;
        else v.playbackRate = 1;
        if (v.paused) { v.play().catch(() => { b.style.display = 'block'; }); badge('wait', 'PAUSED'); }
        // Playing within the catch-up band: live. Beyond it, playing faster to get back.
        else if (lag > TARGET + 0.6) badge('behind', 'CATCHING UP'); else badge('live', 'LIVE');
        say(mbps + ' Mbps · ' + Math.round(lag * 1000) + ' ms behind live' +
            (v.videoWidth ? ' · ' + v.videoWidth + 'x' + v.videoHeight : '') + rec);
      }, 500);
      try {
        const r = await fetch('/stream.mp4', { cache: 'no-store', signal: ctl.signal });
        const rd = r.body.getReader();
        for (;;) {
          const { done, value } = await rd.read();
          if (done || !alive()) break;
          bytes += value.length; q.push(value); pump();
        }
      } catch (e) {}
      fail('stream ended');
    });
  }

  return {
    start() {
      if (running) return;
      if (!MS) { badge('off', 'NO VIDEO'); msg('This browser has no Media Source support (iPhone needs iOS 17.1 or later).'); return; }
      if (!MS.isTypeSupported(TYPE)) { badge('off', 'NO VIDEO'); msg('This browser cannot play ' + TYPE); return; }
      running = true; msg(''); badge('wait', 'CONNECTING'); say('Connecting...'); open();
    },
    stop() { running = false; session++; teardown(); b.style.display = 'none'; },
  };
})();

// ---- gallery ------------------------------------------------------------------
const size = n => n >= 1e9 ? (n / 1e9).toFixed(1) + ' GB' : Math.max(1, Math.round(n / 1e6)) + ' MB';
const length = d => d > 0 ? Math.floor(d / 60) + ':' + String(Math.round(d % 60)).padStart(2, '0') : '';
// fpvOS_YYYYMMDD_HHMMSS.mp4 (kestrel_ from earlier builds) - the goggle's own
// clock, as shown on the HUD. Only the digits are read, so either name works.
function when(r) {
  const m = /(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(r.name);
  return m ? m[1] + '-' + m[2] + '-' + m[3] + ' ' + m[4] + ':' + m[5] + ':' + m[6] : r.name;
}
const url = r => '/dvr/' + encodeURIComponent(r.name);

async function gallery() {
  const l = $('list');
  if (!l.children.length) l.innerHTML = '<div class="empty">Loading...</div>';
  let j;
  try { j = await (await fetch('/api/recordings', { cache: 'no-store' })).json(); }
  catch (e) { l.innerHTML = '<div class="empty">Could not list the recordings.</div>'; return; }
  if (!j.recordings.length) { l.innerHTML = '<div class="empty">No recordings yet - press REC on the VRX.</div>'; return; }
  l.innerHTML = '';
  for (const r of j.recordings) {
    const d = document.createElement('div');
    d.className = 'rec';
    d.innerHTML = '<div class="shot"><img class="thumb" alt=""></div>' +
                  '<div class="info"><span class="t"></span><span class="m"></span></div><div class="acts"></div>';
    const shot = d.querySelector('.shot');
    thumb(d.querySelector('.thumb'), r);
    if (length(r.duration)) {
      const b = document.createElement('span'); b.className = 'badge len'; b.textContent = length(r.duration);
      shot.append(b);
    }
    if (r.recording) {
      const b = document.createElement('span'); b.className = 'badge rec-on'; b.textContent = '● RECORDING';
      shot.append(b);
    }
    d.querySelector('.t').textContent = when(r);
    d.querySelector('.m').textContent = size(r.size);
    const acts = d.querySelector('.acts');
    if (r.playable) {
      const p = document.createElement('button');
      p.className = 'btn solid'; p.textContent = 'PLAY'; p.onclick = () => play(r);
      acts.append(p);
    }
    if (!r.recording) {
      const a = document.createElement('a');
      a.className = 'btn'; a.textContent = 'SAVE'; a.href = url(r) + '?dl=1'; a.download = r.name;
      const x = document.createElement('button');
      x.className = 'btn quiet'; x.textContent = 'DELETE'; x.onclick = () => remove(r);
      acts.append(a, x);
    }
    if (!acts.children.length) acts.remove();
    l.append(d);
  }
}

// A frame of the recording, made on the goggle the first time it is asked for;
// until then the server answers 202 and the image tries again.
function thumb(img, r) {
  if (r.recording || !r.playable) return;
  let tries = 0;
  img.onerror = () => { if (++tries < 40) setTimeout(() => { img.src = '/thumb/' + encodeURIComponent(r.name) + '?t=' + tries; }, 700); };
  img.src = '/thumb/' + encodeURIComponent(r.name);
  img.classList.add('play');
  img.onclick = () => play(r);
}

// Anyone on the goggle's network can reach this, so it asks first; the server
// refuses the recording in progress, and anything outside the DVR folder.
async function remove(r) {
  if (!confirm('Delete the recording from ' + when(r) + '?\nThis cannot be undone.')) return;
  try {
    const res = await fetch(url(r), { method: 'DELETE' });
    if (!res.ok) alert('Could not delete it (' + res.status + ').');
  } catch (e) { alert('Could not delete it.'); }
  gallery();
}

function play(r) {
  $('pt').textContent = when(r);
  $('pd').href = url(r) + '?dl=1'; $('pd').download = r.name;
  const pv = $('pv');
  pv.src = url(r);
  $('player').classList.add('on');
  pv.play().catch(() => {});
}
$('pc').onclick = () => {
  const pv = $('pv');
  pv.pause(); pv.removeAttribute('src'); pv.load();
  $('player').classList.remove('on');
};

// ---- time zone ----------------------------------------------------------------
// SYSTEM > Time Zone sets the goggle's clock and the country whose channel rules
// its channel page shows. A phone knows its own zone, so one tap copies it over.
async function tz() {
  const el = $('tz');
  let mine = '';
  try { mine = Intl.DateTimeFormat().resolvedOptions().timeZone || ''; } catch (e) {}
  let cur;
  try {
    cur = await (await fetch('/api/timezone?phone=' + encodeURIComponent(mine), { cache: 'no-store' })).json();
  } catch (e) { return; }
  el.textContent = '';
  const t = document.createElement('span');
  t.textContent = 'VRX time zone: ' + (cur.zone ? cur.zone + ' (' + cur.country_name + ')' : 'not set');
  el.appendChild(t);
  if (!mine) return;
  if (!cur.phone) {
    const n = document.createElement('span');
    n.textContent = '(this phone\'s, ' + mine + ', is not in the VRX\'s list)';
    el.appendChild(n);
  } else if (cur.phone !== cur.zone) {
    const btn = document.createElement('button');
    btn.className = 'btn';
    btn.textContent = 'USE THIS PHONE\'S: ' + cur.phone;
    btn.onclick = async () => {
      btn.disabled = true;
      try { await fetch('/api/timezone?zone=' + encodeURIComponent(cur.phone), { method: 'POST' }); } catch (e) {}
      tz();
    };
    el.appendChild(btn);
  }
}

// ---- tabs ---------------------------------------------------------------------
function show(tab) {
  for (const [btn, sec] of [['tl', 'live'], ['tg', 'gallery']]) {
    $(btn).classList.toggle('on', sec === tab);
    $(sec).classList.toggle('on', sec === tab);
  }
  theme();
  document.body.classList.toggle('watching', tab === 'live');
  if (tab === 'live') { live.start(); tz(); } else { live.stop(); gallery(); }
  history.replaceState(null, '', location.pathname + location.search + (tab === 'gallery' ? '#gallery' : ''));
}
$('tl').onclick = () => show('live');
$('tg').onclick = () => show('gallery');
show(location.hash === '#gallery' ? 'gallery' : 'live');
</script></body></html>
)HTML";

// ---- the live view, on every receiver's server (httpd/) --------------------------

namespace {

constexpr size_t kQueueMax    = 16;                // pictures waiting for the thread
constexpr int    kSndBuf      = 256 << 10;         // the viewer socket's kernel buffer
// A viewer whose backlog has stayed over skip_bytes this long is not catching
// up: given up on. A size limit cannot say it - mux_item stops queuing at
// skip_bytes, so the backlog never grows much past it.
constexpr uint64_t kBehindUs  = 10000000;
// /api/plog lines into the log, at most, a second: the log is on the card.
constexpr unsigned kPlogPerSec = 10;

struct Item {
    std::shared_ptr<std::vector<uint8_t>> au;
    bool key;
};

// After the last viewer leaves, the screen encoder keeps running this long: a
// page reconnecting (WiFi, a decode error) is back within a second.
constexpr uint64_t kScreenIdleUs = 10000000;

// A viewer of /stream.mp4: the server's client, held open, with its muxer.
struct Viewer : httpd::Conn::State {
    explicit Viewer(httpd::Conn* c) : conn(c) {}
    ~Viewer() override {
        if (mux) {                  // same order as the DVR
            MP4E_close(mux);
            mp4_h26x_write_close(&wr);
        }
    }
    httpd::Conn* conn;
    bool need_key = true;           // skipping until a keyframe
    MP4E_mux_t* mux = nullptr;
    mp4_h26x_writer_t wr{};
    unsigned gen = 0;               // the screen source its muxer was made for
    int dur = 750;                  // sample duration, 90 kHz ticks
    int64_t written = 0;            // bytes the muxer has emitted
    uint64_t behind_since_us = 0;   // backlog over skip_bytes since then, 0 not behind
};

Viewer* viewer(httpd::Conn* c) { return c->held ? static_cast<Viewer*>(c->state.get()) : nullptr; }

// minimp4 writes forward only in fragmented mode, except for an optional
// header rewrite when the file is closed - which a live stream never needs.
int mux_write(int64_t offset, const void* buf, size_t size, void* token) {
    Viewer* v = static_cast<Viewer*>(token);
    if (offset != v->written) return 0;
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    v->conn->out.insert(v->conn->out.end(), p, p + size);
    v->written += (int64_t)size;
    return 0;
}

std::string hex_colour(const float c[3]) {
    char b[8];
    snprintf(b, sizeof(b), "#%02x%02x%02x", (int)lroundf(c[0] * 255), (int)lroundf(c[1] * 255),
             (int)lroundf(c[2] * 255));
    return b;
}

// Annex-B (start codes) to an MP4 sample (4-byte big-endian length per NAL).
// strip_ps: an H.264 stream's SPS/PPS/AUD are left out - they are in the
// avcC already, and Safari refuses a sample that repeats them.
void annexb_to_sample(const std::vector<uint8_t>& in, std::vector<uint8_t>& out, bool strip_ps = false) {
    out.clear();
    const size_t n = in.size();
    size_t i = 0, start = SIZE_MAX;
    auto emit = [&](size_t a, size_t b) {
        while (b > a && in[b - 1] == 0) b--;           // trailing zero bytes of the next start code
        if (b <= a) return;
        if (strip_ps) {
            const int t = in[a] & 0x1F;
            if (t == 7 || t == 8 || t == 9) return;
        }
        const uint32_t len = (uint32_t)(b - a);
        const uint8_t be[4] = {(uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
        out.insert(out.end(), be, be + 4);
        out.insert(out.end(), in.begin() + (long)a, in.begin() + (long)b);
    };
    while (i + 3 <= n) {
        if (in[i] == 0 && in[i + 1] == 0 && in[i + 2] == 1) {
            if (start != SIZE_MAX) emit(start, i);
            start = i + 3;
            i += 3;
        } else {
            i++;
        }
    }
    if (start != SIZE_MAX) emit(start, n);
}

// Each NAL of an Annex-B buffer with a 4-byte start code of its own.
std::vector<std::vector<uint8_t>> split_nals(const uint8_t* p, size_t n) {
    std::vector<std::vector<uint8_t>> v;
    size_t i = 0, start = SIZE_MAX;
    auto emit = [&](size_t a, size_t b) {
        while (b > a && p[b - 1] == 0) b--;
        if (b <= a) return;
        std::vector<uint8_t> nal = {0, 0, 0, 1};
        nal.insert(nal.end(), p + a, p + b);
        v.push_back(std::move(nal));
    };
    while (i + 3 <= n) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if (start != SIZE_MAX) emit(start, i);
            start = i + 3;
            i += 3;
        } else {
            i++;
        }
    }
    if (start != SIZE_MAX) emit(start, n);
    return v;
}

} // namespace

// The VRX Pro's own on the server: the page, its live view and what the page
// asks beside the recordings (theme, time zone, fonts). All on the server's
// thread but feed_screen() and set_screen_source(), from the encoder's.
struct WebStream::Impl : httpd::Extension {
    httpd::Server server;
    std::atomic<int> viewers{0};   // streaming clients, read lock-free by feed_screen()
    // Unsent bytes past which a viewer skips to the next keyframe: about a
    // second at the web view's cap.
    size_t skip_bytes = 0;
    std::atomic<bool> want_screen_key{false};
    bool screen_on = false;        // server thread: the encoder asked for
    uint64_t idle_since = 0;       // server thread: no viewer since then, us
    uint64_t screen_since = 0;     // server thread: asked for since then, us
    uint64_t retry_us = 0;         // server thread: asked again then, us
    std::atomic<uint64_t> last_screen_us{0};   // the encoder's last picture, us
    unsigned cur_gen = 0;          // server thread: the source being muxed

    std::mutex m;                  // guards everything below
    std::deque<Item> q;
    // The screen source: SPS/PPS, size, picture duration, and a generation
    // that changes with any of them.
    std::vector<std::vector<uint8_t>> screen_ps;
    int sw = 0, sh = 0, sdur = 0;
    unsigned screen_gen = 0;
    unsigned q_dropped = 0;        // pictures dropped off q (the thread behind)

    // Server thread: /api/plog lines in this second, and those let go.
    uint64_t plog_second_us = 0;
    unsigned plog_lines = 0, plog_dropped = 0;

    bool on_request(httpd::Conn& conn, const httpd::Request& rq) override;
    void before_io(std::vector<httpd::Conn*>& clients) override;
    void after_io(std::vector<httpd::Conn*>& clients) override;
    void on_drop(httpd::Conn& c) override;
    void mux_item(httpd::Conn* c, Viewer* v, const Item& it,
                  const std::vector<std::vector<uint8_t>>& ps_now, int w_now, int h_now,
                  int dur_now);
};

WebStream& WebStream::instance() {
    static WebStream s;
    return s;
}

bool WebStream::start(int port) {
    if (impl_) return true;
    Impl* d = new Impl();
    d->skip_bytes = (size_t)DvrRecorder::instance().web_cap_kbps() * 1000 / 8;
    httpd::Dvr dvr;
    dvr.active = [] { return DvrRecorder::instance().current_file(); };
    dvr.make_thumbnail = [](const std::string& name) { dvr_lib::request_thumbnail(name); };
    // SYSTEM > Debug's logs on the card, for the fpvOS Companion's Save logs.
    // While the card is the computer's (DVR > USB Storage) the log is off,
    // and reads so here.
    dvr.debug = [] { return sd_log::wanted(); };
    dvr.log = [] { return sd_log::current_path(); };
    dvr.sync_log = [] { sd_log::flush(); };
    // A picture of the screen, for the Companion's Diagnostics: the screen
    // recorder's compositor makes it (DvrRecorder::set_shot_watching). A
    // screen encoder that cannot start says so at once.
    shot::box().on_want([](bool on) { DvrRecorder::instance().set_shot_watching(on); });
    dvr.screenshot = [](const std::string& id) { return shot::box().ask(id); };
    httpd::Options opt;
    opt.name = "webstream";
    if (!d->server.start(port, dvr, d, opt)) {
        delete d;
        return false;
    }
    impl_ = d;
    printf("webstream: serving live video on http://<goggle>:%d/\n", port);
    return true;
}

void WebStream::stop() {
    Impl* d = impl_;
    if (!d) return;
    d->server.stop();
    impl_ = nullptr;
    delete d;
}

void WebStream::recording_finished(const std::string& name) {
    if (dvr_lib::safe_name(name) && dvr_lib::ends_with(name, ".mp4")) dvr_lib::request_thumbnail(name);
}

void WebStream::set_screen_source(const std::vector<uint8_t>& header, int w, int h, int dur90k) {
    Impl* d = impl_;
    if (!d) return;
    auto ps = split_nals(header.data(), header.size());
    {
        std::lock_guard<std::mutex> lk(d->m);
        // A viewer's muxer holds the SPS/PPS and size: only a change in them
        // restarts it. Its picture duration is its own (fixed per viewer), so
        // another encoder's period a tick off (the recording's slots x 2 vs
        // every 4th refresh) is no reason to reconnect.
        d->sdur = dur90k > 0 ? dur90k : 3000;
        if (ps == d->screen_ps && w == d->sw && h == d->sh) return;
        d->screen_ps = std::move(ps);
        d->sw = w; d->sh = h;
        d->screen_gen++;
        d->q.clear();
    }
    printf("webstream: screen source %dx%d, %.2f fps\n", w, h, 90000.0 / (dur90k > 0 ? dur90k : 3000));
    d->server.wake();
}

bool WebStream::feed_screen(const uint8_t* p, size_t n, int dur) {
    Impl* d = impl_;
    if (!d || !n) return false;
    d->last_screen_us.store(get_time_us(), std::memory_order_relaxed);
    if (d->viewers.load(std::memory_order_relaxed) == 0) return false;
    bool key = false;   // an IDR slice in it
    for (size_t i = 0; i + 3 < n && !key; i++)
        key = p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && (p[i + 3] & 0x1F) == 5;
    auto au = std::make_shared<std::vector<uint8_t>>(p, p + n);
    (void)dur;   // every picture is the source's duration (constant rate, see DVR)
    {
        std::lock_guard<std::mutex> lk(d->m);
        if (d->q.size() >= kQueueMax) { d->q.pop_front(); d->q_dropped++; }
        d->q.push_back({au, key});
    }
    d->server.wake();
    return d->want_screen_key.load(std::memory_order_relaxed);
}

// ---- on the server's thread ------------------------------------------------------

// New pictures: mux each one into every viewer's buffer.
void WebStream::Impl::before_io(std::vector<httpd::Conn*>& clients) {
    std::deque<Item> items;
    std::vector<std::vector<uint8_t>> ps_now;
    int w_now, h_now, dur_now;
    unsigned dropped = 0;
    {
        std::lock_guard<std::mutex> lk(m);
        items.swap(q);
        dropped = q_dropped; q_dropped = 0;
        ps_now = screen_ps;
        w_now = sw; h_now = sh;
        dur_now = sdur;
        cur_gen = screen_gen;
    }
    // A new screen source (another encoder, another size): a viewer's
    // muxer was made for the old one, so the page connects again.
    for (httpd::Conn* c : clients)
        if (Viewer* v = viewer(c))
            if (v->mux && v->gen != cur_gen && c->fd >= 0) {
                printf("webstream: viewer %d - the screen source changed, reconnecting it\n", c->fd);
                c->close_now();
            }
    if (dropped) {
        printf("webstream: %u pictures dropped behind - viewers restart at the next keyframe\n", dropped);
        for (httpd::Conn* c : clients)
            if (Viewer* v = viewer(c)) v->need_key = true;
    }
    for (const Item& it : items)
        for (httpd::Conn* c : clients)
            if (Viewer* v = viewer(c))
                if (c->fd >= 0) mux_item(c, v, it, ps_now, w_now, h_now, dur_now);
}

// Viewers too far behind given up; the screen encoder on while anyone
// watches.
void WebStream::Impl::after_io(std::vector<httpd::Conn*>& clients) {
    for (httpd::Conn* c : clients) {
        Viewer* v = viewer(c);
        if (!v || c->fd < 0) continue;
        const bool behind = c->pending() > skip_bytes;
        if (!behind) {
            v->behind_since_us = 0;
        } else if (!v->behind_since_us) {
            v->behind_since_us = get_time_us();
        }
        if (behind && get_time_us() - v->behind_since_us >= kBehindUs) {
            printf("webstream: viewer %d too far behind for %llu s, disconnecting\n",
                   c->fd, (unsigned long long)(kBehindUs / 1000000));
            c->close_now();
        }
    }
    bool waiting = false;
    // Only once it can take one: a keyframe that comes while it is still
    // behind is skipped like the rest, and costs the radio link for nothing.
    for (httpd::Conn* c : clients)
        if (Viewer* v = viewer(c)) waiting |= v->need_key && c->pending() <= skip_bytes;
    // The screen encoder makes a keyframe every 2 s by itself; one is
    // forced only for a viewer waiting to start. It runs while anyone
    // watches, and a little longer (kScreenIdleUs).
    want_screen_key.store(waiting, std::memory_order_relaxed);
    const uint64_t now = get_time_us();
    if (viewers.load() > 0) {
        idle_since = 0;
        if (!screen_on) {
            screen_on = true;
            screen_since = now;
            DvrRecorder::instance().set_web_watching(true);
        } else {
            // Nothing from the encoder for 3 s: it could not start (the
            // screen not known yet, no encoder) - ask again, every 3 s.
            const uint64_t last = std::max(last_screen_us.load(std::memory_order_relaxed), screen_since);
            if (now - last > 3000000 && now - retry_us > 3000000) {
                retry_us = now;
                DvrRecorder::instance().web_retry();
            }
        }
    } else if (screen_on) {
        if (!idle_since) idle_since = now;
        else if (now - idle_since > kScreenIdleUs) {
            screen_on = false;
            DvrRecorder::instance().set_web_watching(false);
        }
    }
}

void WebStream::Impl::on_drop(httpd::Conn& c) {
    if (!viewer(&c)) return;
    viewers--;
    printf("webstream: viewer disconnected (%d watching)\n", viewers.load());
}

bool WebStream::Impl::on_request(httpd::Conn& conn, const httpd::Request& rq) {
    httpd::Conn* c = &conn;
    const std::string& method = rq.method;
    const std::string& path = rq.path;
    const std::string& query = rq.query;
    auto reply = [c](const char* status, const char* type, const std::string& body) {
        httpd::send_reply(*c, status, type, body);
    };

    if (path == "/" || path == "/index.html") {
        // The codec string MSE is given: H.264 Main as the VEPU encodes it,
        // level 4.2 (1080p60), covering both the web view's encoder and a
        // screen recording's.
        std::string page = kPage;
        const char* cs = "avc1.4d402a";
        const size_t p = page.find("__CODEC__");
        if (p != std::string::npos) page.replace(p, 9, cs);
        reply("200 OK", "text/html; charset=utf-8", page);
    } else if (path == "/stream.mp4") {
        static const char hdr[] =
            "HTTP/1.1 200 OK\r\nContent-Type: video/mp4\r\nCache-Control: no-store\r\n"
            "Connection: close\r\n\r\n";
        c->out.insert(c->out.end(), hdr, hdr + sizeof(hdr) - 1);
        c->held = true;                         // its Extension's from now on: this one's
        c->state.reset(new Viewer(c));
        // Small, so a backlog shows up here within a fraction of a second.
        // Left to autotune it grew to 8 MB - five seconds of a 13 Mbit/s
        // stream queued unseen while the page froze, waiting for it to drain
        // over a WiFi that had dipped below the video's rate.
        setsockopt(c->fd, SOL_SOCKET, SO_SNDBUF, &kSndBuf, sizeof(kSndBuf));
        // Sent at the web view's cap, never faster - a keyframe, or what
        // piled up while the WiFi stalled, goes out paced instead of as a
        // burst the goggle's WiFi (and a dozing iPhone) chokes on.
        {
            const uint32_t rate = (uint32_t)DvrRecorder::instance().web_cap_kbps() * 1000 / 8;   // bytes/s
            setsockopt(c->fd, SOL_SOCKET, SO_MAX_PACING_RATE, &rate, sizeof(rate));
        }
        // A phone that walks out of range without closing: its socket is given
        // up once nothing it was sent has been acknowledged for this long,
        // instead of the kernel's 15-30 minutes of retransmission - the viewer
        // count, and with it the screen encoder, follow.
        const unsigned user_timeout_ms = 20000;
        setsockopt(c->fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &user_timeout_ms, sizeof(user_timeout_ms));
        viewers++;
        printf("webstream: viewer %d connected (%d watching)\n", c->fd, viewers.load());
    } else if (path == "/api/plog") {
        // ?debug=1 on the page: its player's state, a line at a time, into
        // this log (what a phone's browser does is otherwise out of sight).
        // kPlogPerSec lines a second from all pages together, the rest only
        // counted: the log is on the card, and any page could fill it.
        const uint64_t now = get_time_us();
        if (now - plog_second_us >= 1000000) { plog_second_us = now; plog_lines = 0; }
        if (plog_lines < kPlogPerSec) {
            plog_lines++;
            if (plog_dropped) {
                printf("webpage: %u lines left out (more than %u a second)\n", plog_dropped, kPlogPerSec);
                plog_dropped = 0;
            }
            std::string m;
            for (size_t i = query.compare(0, 2, "m=") == 0 ? 2 : query.size(); i < query.size() && m.size() < 400; i++) {
                char ch = query[i];
                if (ch == '%' && i + 2 < query.size()) { ch = (char)strtol(query.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
                else if (ch == '+') ch = ' ';
                m += (ch >= 32 && ch < 127) ? ch : '?';
            }
            printf("webpage %d: %s\n", c->fd, m.c_str());
        } else {
            plog_dropped++;
        }
        reply("204 No Content", "text/plain", "");
    } else if (path == "/api/theme") {
        // The HUD's current theme, for the page to dress itself in.
        const HudTheme& t = hud_theme_current();
        reply("200 OK", "application/json",
              std::string("{\"name\":\"") + t.name + "\",\"text\":\"" + hex_colour(t.text) +
              "\",\"data\":\"" + hex_colour(t.data) + "\",\"accent\":\"" + hex_colour(t.accent) +
              "\",\"ground\":\"" + hex_colour(t.ground) + "\",\"quiet\":\"" + hex_colour(t.quiet) + "\"}");
    } else if (path == "/api/timezone") {
        // SYSTEM > Time Zone. GET: the zone in force, and with ?phone= the zone a
        // phone reports as the goggle names it ("" when it has no such zone).
        // POST ?zone=: pick it (old names like Asia/Calcutta are found too).
        auto arg = [&](const char* key) {
            const std::string k = std::string(key) + "=";
            size_t p = 0;
            while (p < query.size()) {
                size_t e = query.find('&', p);
                if (e == std::string::npos) e = query.size();
                if (query.compare(p, k.size(), k) == 0) {
                    std::string v;
                    for (size_t i = p + k.size(); i < e; i++) {
                        if (query[i] == '%' && i + 2 < e) {
                            v += (char)strtol(query.substr(i + 1, 2).c_str(), nullptr, 16);
                            i += 2;
                        } else v += query[i] == '+' ? ' ' : query[i];
                    }
                    return v;
                }
                p = e + 1;
            }
            return std::string();
        };
        auto json_str = [](const std::string& t) {
            std::string o;
            for (char ch : t) { if (ch == '"' || ch == '\\') o += '\\'; o += ch; }
            return o;
        };
        if (method == "POST") {
            const int z = zones::find(arg("zone"));
            if (z < 0) {
                reply("404 Not Found", "application/json", "{\"error\":\"no such time zone\"}");
                return true;
            }
            zones::select(z);
            if (gnd::Radio* r = WebStream::instance().radio_) r->region_changed();   // AUTO's channels
            printf("webstream: time zone set to %s from the web page\n", zones::zone(z).name);
        }
        const int z = zones::selected();
        const int pz = zones::find(arg("phone"));
        std::string j = "{\"zone\":\"";
        if (z >= 0) {
            const zones::Country& c = zones::country(zones::zone(z).country);
            j += json_str(zones::zone(z).name) + "\",\"country\":\"" + c.code +
                 "\",\"country_name\":\"" + json_str(c.name);
        } else {
            j += "\",\"country\":\"\",\"country_name\":\"";
        }
        j += "\",\"phone\":\"" + std::string(pz >= 0 ? zones::zone(pz).name : "") + "\"}";
        reply("200 OK", "application/json", j);
    } else if (path == "/font/ChakraPetch-SemiBold.ttf" || path == "/font/ChakraPetch-Medium.ttf") {
        // The app's own face (SIL OFL), shipped in the image.
        httpd::serve_file(*c, rq, "/usr/share/fonts/truetype/chakra-petch/" + path.substr(6), "font/ttf",
                          "Cache-Control: max-age=86400\r\n");
    } else {
        return false;
    }
    return true;
}

void WebStream::Impl::mux_item(httpd::Conn* c, Viewer* v, const Item& it,
                               const std::vector<std::vector<uint8_t>>& ps_now,
                               int w_now, int h_now, int dur_now) {
    if (c->fd < 0) return;
    // Behind: stop adding until the backlog drains, then pick up at a keyframe
    // so the phone never decodes a picture whose references it skipped.
    if (c->pending() > skip_bytes) {
        if (!v->need_key)
            printf("webstream: viewer %d behind (%zu KB unsent), skipping to the next keyframe\n",
                   c->fd, c->pending() / 1024);
        v->need_key = true;
        return;
    }
    if (v->need_key) {
        if (!it.key) return;
        if (!v->mux) {
            if (ps_now.empty()) return;          // nothing to build hvcC/avcC from yet
            v->dur = dur_now > 0 ? dur_now : 750;
            v->gen = cur_gen;
            v->mux = MP4E_open(0, 1 /*fragmented*/, v, mux_write);
            if (!v->mux || MP4E_STATUS_OK != mp4_h26x_write_init(&v->wr, v->mux, w_now, h_now, 0 /* H.264 */)) {
                printf("webstream: muxer init failed\n");
                c->close_now();
                return;
            }
            // Each parameter set exactly once: minimp4 appends a repeated one
            // to hvcC as a second, malformed entry (see Ar8030Link::emit_nal).
            for (const auto& p : ps_now)
                mp4_h26x_write_nal(&v->wr, p.data(), (int)p.size(), v->dur);
        }
        v->need_key = false;
    }
    // The picture as ONE sample, built here rather than by
    // mp4_h26x_write_nal(): that hands every slice after the first to the
    // muxer as a "continuation", which minimp4 honours in a plain MP4 but not
    // in fragmented mode, where each slice became a fragment of its own. This
    // stream sends two slices per picture, so every other sample started
    // mid-picture - FFmpeg shrugged ("First slice in a frame missing"), the
    // iPhone's hardware decoder refused the lot ("media failed to decode").
    static thread_local std::vector<uint8_t> smp;
    annexb_to_sample(*it.au, smp, true);
    if (!smp.empty()) {
        MP4E_put_sample(v->mux, v->wr.mux_track_id, smp.data(), (int)smp.size(), v->dur,
                        it.key ? MP4E_SAMPLE_RANDOM_ACCESS : MP4E_SAMPLE_DEFAULT);
        // Out now: minimp4 holds a sample until the next one starts (for a
        // picture's continuations, which this one has none of) - one
        // picture of latency in the web view.
        MP4E_flush(v->mux);
    }
}
