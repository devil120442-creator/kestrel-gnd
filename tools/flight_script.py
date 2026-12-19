#!/usr/bin/env python3
"""A flight script from a recording: what the receiver heard, in time order,
for the flight replay (ui/flight_script.hpp) - the HUD-rate test
(tools/test/flight_replay_test.cpp) and kestrel-gnd --flight-script on a bench.

The unified recording's JSON track (dvr/rec_tracks.hpp, MetaJson) keeps the
flight controller's raw MSP responses with their times, and every 100 ms the
readings that changed. The script is plain text, one event a line:

    # fpvOS flight script 1
    # <comments: the source, its build>
    m <t_us> <function> <payload hex>     an MSP response, as the FC sent it
    v <t_us> <key> <number>               a reading (ui/recorded_readings.hpp)
    s <t_us> <key> <text to the line's end>

t_us on the recording's timeline (its first picture at 0).

    tools/flight_script.py RECORDING.mp4 [--from S] [--to S] > flight.script
"""
import argparse
import json
import struct
import sys


def boxes(data, off, end):
    while off + 8 <= end:
        size, typ = struct.unpack('>I4s', data[off:off + 8])
        head = 8
        if size == 1:
            size = struct.unpack('>Q', data[off + 8:off + 16])[0]
            head = 16
        elif size == 0:
            size = end - off
        yield typ.decode('latin1'), off + head, off + size
        off += size


def find(data, off, end, path):
    for typ, body, stop in boxes(data, off, end):
        if typ == path[0]:
            if len(path) == 1:
                yield body, stop
            else:
                yield from find(data, body, stop, path[1:])


def meta_samples(data):
    """(time in 90 kHz, JSON text) of the fpvos.meta+json track's samples."""
    moov = next(find(data, 0, len(data), ['moov']))
    for tb, te in find(data, *moov, ['trak']):
        stbl = next(find(data, tb, te, ['mdia', 'minf', 'stbl']))
        sb, se = next(find(data, *stbl, ['stsd']))
        if data[sb + 12:sb + 16] != b'mett' or b'vnd.fpvos.meta+json' not in data[sb:se]:
            continue

        def table(name):
            b, _ = next(find(data, *stbl, [name]))
            return b + 4                          # past version and flags
        b = table('stsz')
        fixed, n = struct.unpack('>II', data[b:b + 8])
        sizes = [fixed] * n if fixed else list(struct.unpack('>%dI' % n, data[b + 8:b + 8 + 4 * n]))
        b = table('stsc')
        k = struct.unpack('>I', data[b:b + 4])[0]
        stsc = [struct.unpack('>III', data[b + 4 + 12 * i:b + 16 + 12 * i]) for i in range(k)]
        try:
            b = table('stco')
            k = struct.unpack('>I', data[b:b + 4])[0]
            chunks = list(struct.unpack('>%dI' % k, data[b + 4:b + 4 + 4 * k]))
        except StopIteration:
            b = table('co64')
            k = struct.unpack('>I', data[b:b + 4])[0]
            chunks = list(struct.unpack('>%dQ' % k, data[b + 4:b + 4 + 8 * k]))
        b = table('stts')
        k = struct.unpack('>I', data[b:b + 4])[0]
        durations = []
        for i in range(k):
            count, d = struct.unpack('>II', data[b + 4 + 8 * i:b + 12 + 8 * i])
            durations += [d] * count
        s = t = 0
        for ci, off in enumerate(chunks):
            per = [row[1] for row in stsc if row[0] <= ci + 1][-1]
            for _ in range(per):
                if s >= n:
                    break
                yield t, data[off:off + sizes[s]].decode('utf8', 'replace')
                off += sizes[s]
                t += durations[s] if s < len(durations) else 0
                s += 1
        return
    raise SystemExit('no fpvos.meta+json track: not a unified recording')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('recording')
    ap.add_argument('--from', dest='start', type=float, default=0, help='seconds into the recording')
    ap.add_argument('--to', dest='stop', type=float, default=1e9, help='seconds into the recording')
    a = ap.parse_args()
    with open(a.recording, 'rb') as f:
        data = f.read()
    events, build = [], ''
    first = True
    for t90, text in meta_samples(data):
        sample = json.loads(text)
        if first:                                # the header: what made it
            first = False
            build = sample.get('build', '')
            continue
        t_us = t90 * 100 // 9
        for key, value in sample.items():
            if key == 'msp':
                for when, function, payload in value:
                    events.append((int(when), 'm', '%d %d %s' % (int(when), function, payload or '-')))
            elif key == 'text':
                for k, v in value.items():
                    events.append((t_us, 's', '%d %s %s' % (t_us, k, str(v).replace('\n', ' '))))
            elif isinstance(value, (int, float)) and not isinstance(value, bool):
                events.append((t_us, 'v', '%d %s %.9g' % (t_us, key, value)))
            elif isinstance(value, bool):
                events.append((t_us, 'v', '%d %s %d' % (t_us, key, int(value))))
    events.sort(key=lambda e: e[0])
    lo, hi = int(a.start * 1e6), int(a.stop * 1e6)
    out = sys.stdout
    out.write('# fpvOS flight script 1\n')
    out.write('# from %s, %s\n' % (a.recording.rsplit('/', 1)[-1], build))
    if a.start or a.stop < 1e9:
        out.write('# %.1f s to %.1f s of it, its times kept\n' % (a.start, min(a.stop, events[-1][0] / 1e6 if events else 0)))
    for t, kind, rest in events:
        if lo <= t <= hi:
            out.write('%s %s\n' % (kind, rest))


if __name__ == '__main__':
    main()
