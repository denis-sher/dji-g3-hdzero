# Help testing

Best is a tester who has **both** goggles: Goggles 3 with this mod, and the video system's own goggles. Both can receive the same quad at the same time, so every comparison is fair.

The steps below are for the Goggles 3. Goggles N3 tests are on the bench only: see [BUILD-N3.md](BUILD-N3.md).

## Before you start

- **Fly with the system's own goggles, never with the mod.** The Goggles 3 only lie next to you and record.
- Goggles 3 need firmware `01.00.1600`. [Install the mod](../README.md#install) into memory only: a restart removes it.
- Use 720p60, a channel and a power that are allowed where you are, and set **RF Band** to **Wide**.
- A quad on the bench gets hot: blow air at it, use low power and unplug it between the runs.
- Set **Settings** to `Advanced` to see all settings. After a change of **Engine**, press **BACK** and open the channel again.
- Leave every setting that is not named here at its default.

## The three setups

| | Engine | Also on |
|---|---|---|
| **A** | `E3T` | nothing |
| **B** | `E3T` | *E3T receiver* `v4` |
| **C** | `DSP (recommended)` | nothing (the defaults) |

If you only have time for two, take **A** and **C**.

## Test 1: does it work? (5 minutes)

Quad on the bench, 2 to 3 m away. Open the channel with A, B and C in turn and watch for one minute each. Is there a picture? Does it start every time? Does **BACK** bring the DJI radio back?

## Test 2: latency (15 minutes)

For this test also turn on **Panel at camera rate**, in all setups. Do not record on the goggles.

1. Put the quad on a table, fixed, with its camera towards a white wall. A lamp lights up the wall, not the camera.
2. Put both goggles side by side, both on the quad's channel. Rest a phone so that it sees **one lens of each** and **the lit wall**, all in one picture.
3. Film in slow motion at **240 fps**. Lock focus and exposure.
4. Open the channel and wait **60 seconds**: the panel goes black for a moment while it changes its rate.
5. Switch the lamp off and on 50 times, at uneven times, about one second apart.
6. Do the next setup. **Do not move anything in between.**

Send the clips as they are, not through a messenger that makes them smaller.

## Test 3: reception (3 flights of 2 to 3 minutes)

Turn **Panel at camera rate** off again: with it, the goggles record only 30 pictures a second.

1. Put the Goggles 3 as close as you can to the goggles you fly with, at the same height.
2. Record on **both** goggles.
3. Fly the same route with A, B and C: first near and slow, then near with fast turns and flips, then behind a tree or through a room.
4. Then farther away, in sight and only as far as your own goggles have a good picture.
5. Fly A once more at the end. If it differs from the first time, the place has changed and not the mod.

## IQ recorder

For range and receiver work without flying these goggles: they lie beside you and only record, while you fly on other
goggles (HDZero with its DVR). **Engine → IQ recorder** (or `iq_rec=1` in `dev.conf`), then open the channel. The
status page says `IQ RECORDING`, the file, its length, the gain and frames dropped; BACK or the Record button stops it.

- One antenna (`iq_ant`, default the strongest at the start), the radio's own 27.000 MS/s with its +500 kHz NCO (the
  channel at 0 Hz), 8+8-bit I/Q: **54 MB/s**, 3.2 GB a minute. A 256 GB card holds about 75 minutes.
- Files in `OpenOFDM/` on the card: `IQ_NNNN.iqp` (and `IQ_NNNN_2.iqp`, ... every 3.9 GB: one stream, `cat` joins them)
  and `IQ_NNNN.json` (frequency, antenna, gain, start time UTC, every gain change with its sample, what was lost).
- An `.iqp` is the radio's frames back to back, as `OFDM_DUMP` writes them: a 16-byte header (`struct iqp_frame_hdr`,
  [`view/iq_pack.h`](../view/iq_pack.h)) with the frame's shift and the samples lost before it, then int8 I, int8 Q a
  sample. `open_ofdm_view --replay IQ_0001.iqp` reads that format with E3T (host test: the IQ88 frames decode; the replay command itself not yet run on a recording).
- [`tools/iq2cs16.py`](../tools/iq2cs16.py) makes plain samples of it, lost ones as zeros so the time is kept:
  `-f demod` is `open_ofdm_view demod-batch <file> --ant1 --offset 0` input (8 bytes a sample, the antenna in both
  slots), `-f cs16` / `cs8` / `cf32` for other tools; `--start`/`--seconds` cut a window, `--info` only summarizes.
- The log has a line every 2 s: `iq rec: card .. MB/s, radio .. MS/s; queue .. of .. MB (fullest ..); dropped ..`.
  Frames are dropped only when the card stands still longer than the queue holds (`iq_ram_mb`, 48 MB: 0.9 s); if it keeps
  dropping, the card is too slow for 54 MB/s: try `iq_bits=6` (40.5 MB/s).
- Not tested on the goggles yet: whether the radio keeps 54 MB/s over USB (the log's `fmt 8` and `radio 27.00 MS/s`),
  and the card's speed.

## What to send

- The recordings of both goggles and the clips, named by setup (`A`, `B`, `C`)
- Goggles firmware, the VTX, camera, channel and power, and which antennas each pair of goggles has
- The log, under **Home → OpenOFDM log**. Look through it before you send it
- What you saw yourself: breakup, freezes, delay, anything strange

Post it on [Discord](https://discord.gg/6zQ3ApQqKN) or as an [issue](https://github.com/fpvdangy/dji-goggles-3-dangy-ofdm/issues). "It did not work" helps too.
