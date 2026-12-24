# SPDX-License-Identifier: AGPL-3.0-or-later
"""Synthetic test of iq2cs16.py: IQ88 and IQ66 frames with shifts and lost samples, two parts and a cut-off last frame,
to demod-batch's 8-byte layout, cs16, cs8 and a time window. Usage: test_iq2cs16.py [WORKDIR]"""
import os
import struct
import sys
import tempfile

import numpy as np
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import iq2cs16 as iq

HDR = struct.Struct('<IHBBHHI')
fails = 0


def check(cond, what):
    global fails
    if not cond:
        print('FAIL', what)
        fails += 1


def frame88(seq, x, shift, lost):
    """x: int16 samples (n, 2) -> one IQ88 frame as the hook packs it"""
    v = np.clip(x >> shift, -128, 127).astype(np.int8)
    return HDR.pack(iq.MAGIC, seq & 0xffff, iq.FMT_IQ88, shift, len(x), 900, lost) + v.tobytes()


def frame66(seq, x, shift, lost):
    v = np.clip(x >> shift, -32, 31).astype(np.int32) & 63
    w = v[0::2, 0] | (v[0::2, 1] << 6) | (v[1::2, 0] << 12) | (v[1::2, 1] << 18)
    b = np.stack([w & 255, (w >> 8) & 255, (w >> 16) & 255], axis=1).astype(np.uint8)
    return HDR.pack(iq.MAGIC, seq & 0xffff, iq.FMT_IQ66, shift, len(x), 900, lost) + b.tobytes()


def recon(x, shift, bits):
    lim = 1 << (bits - 1)
    v = np.clip(x >> shift, -lim, lim - 1).astype(np.int32)
    return (2 * v + 1) << (shift - 1) if shift else v


def run(work):
    rng = np.random.default_rng(1)
    for bits, mk in ((8, frame88), (6, frame66)):
        n = 15864 if bits == 8 else 21152
        frames, want = [], []
        lost_at = {3: 500, 7: 12345}
        for k in range(10):
            sh = 4 if k < 5 else 3
            x = rng.integers(-2000, 2000, size=(n, 2)).astype(np.int32)
            lost = lost_at.get(k, 0) if k else 99           # the first frame's lost: no time before it
            frames.append(mk(k, x, sh, lost))
            if k and lost:
                want.append(np.zeros((lost, 2), dtype=np.int32))
            want.append(recon(x, sh, bits))
        want = np.concatenate(want)
        data = b''.join(frames)
        cut = len(data) // 2 + 7
        base = os.path.join(work, 'IQ_%04d' % bits)
        with open(base + '.iqp', 'wb') as f:
            f.write(data[:cut])
        with open(base + '_2.iqp', 'wb') as f:
            f.write(data[cut:] + frames[0][:100])           # a cut-off frame at the very end
        out = os.path.join(work, 'out.bin')

        st = iq.convert(iq.parts_of([base + '.iqp']), out, 'demod')
        y = np.fromfile(out, dtype=np.int16).reshape(-1, 4)
        check(st['frames'] == 10 and st['stream_samples'] == len(want), '%d bits: frames and samples %s' % (bits, st))
        check(np.array_equal(y[:, 0:2], want) and np.array_equal(y[:, 2:4], want), '%d bits: demod layout' % bits)
        check(np.abs(y).max() <= 2047, '%d bits: within demod-batch range' % bits)
        check(st['lost'] == 500 + 12345 and st['lost_events'] == 2, '%d bits: lost' % bits)

        st = iq.convert([base + '.iqp', base + '_2.iqp'], out, 'cs16', start=0.001, seconds=0.002)
        y = np.fromfile(out, dtype=np.int16).reshape(-1, 2)
        a = int(round(0.001 * iq.RATE))
        check(np.array_equal(y, want[a:a + int(round(0.002 * iq.RATE))]), '%d bits: cs16 window' % bits)

        iq.convert([base + '.iqp', base + '_2.iqp'], out, 'cs8')
        y = np.fromfile(out, dtype=np.int8).reshape(-1, 2)
        check(np.array_equal(y, np.clip(want >> 4, -128, 127)), '%d bits: cs8' % bits)

        st = iq.convert([base + '.iqp', base + '_2.iqp'], None, info=True)
        check(st['shifts'] == {4: 5, 3: 5}, '%d bits: shifts %s' % (bits, st['shifts']))

    # a frame header that is not one: refused, not read as samples
    bad = os.path.join(work, 'IQ_9999.iqp')
    with open(bad, 'wb') as f:
        f.write(b'\0' * 64)
    try:
        iq.convert([bad], os.path.join(work, 'x.bin'))
        check(False, 'garbage refused')
    except iq.IqpError:
        pass


if __name__ == '__main__':
    if len(sys.argv) > 1:
        os.makedirs(sys.argv[1], exist_ok=True)
        run(sys.argv[1])
    else:
        with tempfile.TemporaryDirectory() as d:
            run(d)
    print('%d FAILED' % fails if fails else 'iq2cs16: ok')
    sys.exit(1 if fails else 0)
