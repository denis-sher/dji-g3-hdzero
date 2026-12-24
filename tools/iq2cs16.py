#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""IQ recorder files (OpenOFDM/IQ_NNNN.iqp, view/iq_rec.h) to plain samples.

An .iqp file is the radio's frames back to back: a 16-byte header (struct iqp_frame_hdr, view/iq_pack.h: magic u32,
seq u16, fmt u8, shift u8, n u16, peak u16, lost u32), then the payload. IQ88_27M: int8 I, int8 Q a sample; IQ66_27M:
6+6 bits, two samples in 3 bytes. A value v at the frame's shift s is the int16 sample (2v + 1) << (s - 1), on the
radio's own scale (12 bits: full scale about 2047). `lost` samples are missing before a frame; they become zeros, so
sample k of the output is at k / 27e6 s. The parts of one recording (IQ_NNNN.iqp, IQ_NNNN_2.iqp, ...) are one stream:
give them all, in order (or only the first: the others are found).

Outputs (-f):
  demod  8 bytes a sample, int16 I, Q of slot 0 then slot 1: `open_ofdm_view demod-batch <out> --ant1` input. The one
         antenna is written into both slots (demod-batch --ant1 demodulates slot 0 but finds the timing on slot 1).
         Recorded with the radio's +500 kHz NCO the channel is at 0 Hz: give demod-batch --offset 0.
  cs16   int16 I, Q (4 bytes a sample), e.g. for GNU Radio, inspectrum, numpy.
  cs8    int8 I, Q at one fixed shift (--cs8-shift, default 4: the radio's 12 bits to 8), saturated.
  cf32   float32 I, Q, full scale 1.0 = 2048.

Usage: iq2cs16.py IQ_0001.iqp [IQ_0001_2.iqp ...] -o out.bin [-f demod|cs16|cs8|cf32] [--start S] [--seconds T] [--info]
"""
import argparse
import glob
import json
import os
import re
import struct
import sys

import numpy as np

MAGIC = 0x31505149          # IQP_MAGIC "IQP1", view/iq_pack.h
HDR = struct.Struct('<IHBBHHI')
FMT_IQ88 = 8
FMT_IQ66 = 9
RATE = 27000000


class IqpError(Exception):
    pass


def parts_of(paths):
    """The files in order; a lone IQ_NNNN.iqp brings its _2, _3, ... with it"""
    if len(paths) == 1:
        m = re.match(r'^(.*IQ_\d+)\.iqp$', paths[0])
        if m:
            more = []
            k = 2
            while os.path.exists('%s_%d.iqp' % (m.group(1), k)):
                more.append('%s_%d.iqp' % (m.group(1), k))
                k += 1
            return paths + more
    return list(paths)


def payload_bytes(fmt, n):
    f = fmt & 0x0f
    if f == FMT_IQ88:
        return 2 * n
    if f == FMT_IQ66:
        return ((n + 1) // 2) * 3
    raise IqpError('frame format %d is not 27 MS/s I/Q (8 = IQ88, 9 = IQ66)' % f)


def unpack(fmt, shift, n, raw):
    """int16 I, Q of one frame's payload, shape (n, 2)"""
    f = fmt & 0x0f
    if f == FMT_IQ88:
        v = np.frombuffer(raw, dtype=np.int8, count=2 * n).astype(np.int32)
    else:
        b = np.frombuffer(raw, dtype=np.uint8, count=((n + 1) // 2) * 3).astype(np.uint32).reshape(-1, 3)
        w = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)
        f6 = np.stack([(w >> 0) & 63, (w >> 6) & 63, (w >> 12) & 63, (w >> 18) & 63], axis=1).astype(np.int32)
        v = np.where(f6 >= 32, f6 - 64, f6).reshape(-1)[:2 * n]
    if shift >= 1:
        x = (2 * v + 1) << (shift - 1)
    else:
        x = v
    return x.reshape(n, 2)


def frames(paths):
    """(header tuple, payload bytes) of every frame of the stream; a cut-off last frame ends it"""
    buf = b''
    for p in paths:
        with open(p, 'rb') as fh:
            while True:
                more = fh.read(64 << 20)
                if not more:
                    break
                buf += more
                at = 0
                while len(buf) - at >= HDR.size:
                    h = HDR.unpack_from(buf, at)
                    if h[0] != MAGIC:
                        raise IqpError('%s: no frame header at byte %d of the stream' % (p, at))
                    plen = payload_bytes(h[2], h[4])
                    if len(buf) - at < HDR.size + plen:
                        break
                    yield h, buf[at + HDR.size:at + HDR.size + plen]
                    at += HDR.size + plen
                buf = buf[at:]
    if buf:
        sys.stderr.write('iq2cs16: the last %d bytes are a cut-off frame (left out)\n' % len(buf))


def convert(paths, out, kind='demod', start=0.0, seconds=None, cs8_shift=4, info=False):
    """Writes out; returns a summary dict"""
    first = int(round(start * RATE))
    last = None if seconds is None else first + int(round(seconds * RATE))
    pos = 0                 # the stream's sample index (lost ones counted)
    written = 0
    st = dict(frames=0, samples=0, lost=0, lost_events=0, shifts={}, fmt=None, peak_max=0, clipped=0)
    fo = None if info else open(out, 'wb')

    def emit(x):
        nonlocal written
        if fo is None or len(x) == 0:
            return
        if kind == 'demod':
            y = np.empty((len(x), 4), dtype=np.int16)
            y[:, 0:2] = x
            y[:, 2:4] = x
            fo.write(y.tobytes())
        elif kind == 'cs16':
            fo.write(x.astype(np.int16).tobytes())
        elif kind == 'cs8':
            y = np.clip(x >> cs8_shift, -128, 127).astype(np.int8)
            fo.write(y.tobytes())
        else:
            fo.write((x.astype(np.float32) / 2048.0).tobytes())
        written += len(x)

    def put(x):
        """x: the stream's samples from pos on (int32, shape (k, 2)); only those in [first, last) go out"""
        nonlocal pos
        k = len(x)
        a, b = pos, pos + k
        lo = max(a, first)
        hi = b if last is None else min(b, last)
        if hi > lo:
            emit(x[lo - a:hi - a])
        pos = b

    zeros = np.zeros((1 << 16, 2), dtype=np.int32)
    for h, raw in frames(paths):
        _, _, fmt, shift, n, peak, lost = h
        if st['fmt'] is None:
            st['fmt'] = fmt & 0x0f
        elif (fmt & 0x0f) != st['fmt']:
            raise IqpError('the format changes in the stream (%d, then %d)' % (st['fmt'], fmt & 0x0f))
        if st['frames'] and lost:
            st['lost'] += lost
            st['lost_events'] += 1
            left = lost
            while left > 0:
                c = min(left, len(zeros))
                put(zeros[:c])
                left -= c
        x = unpack(fmt, shift, n, raw)
        if kind == 'cs8':
            st['clipped'] += int(np.count_nonzero((x >> cs8_shift) > 127) + np.count_nonzero((x >> cs8_shift) < -128))
        put(x)
        st['frames'] += 1
        st['samples'] += n
        st['shifts'][shift] = st['shifts'].get(shift, 0) + 1
        st['peak_max'] = max(st['peak_max'], peak)
        if last is not None and pos >= last:
            break
    if fo:
        fo.close()
    st['stream_samples'] = pos
    st['written_samples'] = written
    st['seconds'] = pos / RATE
    return st


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('inputs', nargs='+')
    ap.add_argument('-o', '--out')
    ap.add_argument('-f', '--format', default='demod', choices=['demod', 'cs16', 'cs8', 'cf32'])
    ap.add_argument('--start', type=float, default=0.0, help='seconds into the recording')
    ap.add_argument('--seconds', type=float, default=None, help='how many seconds (default: all)')
    ap.add_argument('--cs8-shift', type=int, default=4)
    ap.add_argument('--info', action='store_true', help='only read and summarize, write nothing')
    a = ap.parse_args(argv)
    if not a.info and not a.out:
        ap.error('-o is needed (or --info)')
    paths = parts_of(a.inputs)
    try:
        st = convert(paths, a.out, a.format, a.start, a.seconds, a.cs8_shift, a.info)
    except IqpError as e:
        sys.stderr.write('iq2cs16: %s\n' % e)
        return 2
    side = re.sub(r'(_\d+)?\.iqp$', '.json', paths[0])
    meta = {}
    if os.path.exists(side) and side != paths[0]:
        with open(side) as fh:
            try:
                meta = json.load(fh)
            except ValueError:
                meta = {}
    st['shifts'] = {str(k): v for k, v in sorted(st['shifts'].items())}
    st['files'] = paths
    if meta:
        st['freq_mhz'] = meta.get('freq_mhz')
        st['gain_changes'] = len(meta.get('gain_changes', []))
        st['complete'] = meta.get('complete')
    print(json.dumps(st, indent=1))
    if not a.info and a.format == 'demod':
        print('next: open_ofdm_view demod-batch %s --ant1 --offset 0 -o out.s2sym' % a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
