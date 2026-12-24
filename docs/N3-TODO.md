# Goggles N3 (zv300, fw 01.00.0900): to do

Status on 2026-12-21, branch `feat/goggles-n3` (commit `2e69d92` plus uncommitted changes), tested with a Lux camera (wideband, decoded as `mode=720p60`) on R7, 5880 MHz.

## Where it stands

- Works: the hook loads, the radio streams, it locks, whole frames decode at about 60 per second.
- Wideband on the N3 for now: raw 30.72 MS/s IQ44 (`bw5-30M`) through the stock 20 MHz filters, resampled to 27 MS/s on the goggles' CPU, no NCO.
- All four antennas combined on the second core (`bw5-27M-mrc4`, test.txt `cp=1 cpmode=0 cal=1`): ccef188's fast `ap_mrc4_frame`, with `AP_MRC4_WHITEN` and `AP_MRC4_AVG 3`; whitening noise estimates have a 1/16 total-power floor to limit low-SNR weight spikes. No freezes since the port; no antenna is held back or favoured by name.
- The limit now: the goggles' main CPU has no room left (item 12). Frames are dropped with the decoder queue full, the resampler falls behind, samples are lost at the radio's ring, and that shows as noise in the picture even at 2 m.
- The viewer's log is copied to the SD card: `OPENOFDM/open_ofdm.log` (on the PC: the goggles' USB drive), only while `OPENOFDM/test.txt` exists, as the `cpu` lines. Unplug USB while testing.

### Fixed so far

- [x] Frames dropped by the CPU (`qdrop` +700 every 2 s, about 19 %): the resampling thread taken off core 3, and the decoder on its half-precision path when the CPU has FP16. Now `qdrop` stays flat and `frames` counts.
- [x] Settings' band (Wide/Narrow) obeyed; the scan's hit overrides it only on Auto.
- [x] Channel list as a popup (the live view holds the video plane).

## To do

Antenna names: the log counts by mask bit, the HUD by position, and on the N3 they cross: bit 3 = HUD **A2** (left, outside), bit 2 = HUD **A3** (right, outside), bit 1 = R0, bit 0 = R1 (`ants.hud_swap`).

1. [x] ~~**Keep off antenna bit 2 (HUD A3).**~~ Superseded: the doubt and skip by name were removed at the user's word (A3's oddness may be this unit only); the combination weighs each antenna by its measurements. Measured: bit 3 (A2) `evm` -15 to -18.5 dB, bit 2 (A3) -11 to -12 dB, also when bit 2 had four times the power. In the hook's slow diversity (`IQP_F_ANT_SLOW`) bit 2's meter now counts 6 dB less (`N3_OFDM_DOUBT`), for the switch and its emergency rule. Built 2026-12-20, not yet tested.
2. [ ] **Find out why bit 2 (A3) decodes worse.** Logged now: `open_ofdm: evm by antenna since tune: …` (mean EVM per bit, locked, from 0.5 s after a switch, with the count), and before each stream `open_ofdm: cal N: mode=… taps=… iq re=… im=…` (the start-up calibration: low half of mode 0 = calibrated; I/Q correction Q11, 2048/0 = none). Suspects: its I/Q correction (wrong, or reset by `pk_cal_align` when out of 1536..2560 / ±512), its DC, its delay taps, or the filter. Next: compare A2/A3 in an IQ dump (`OFDM_DUMP`).
2b. [x] **The 500 kHz tuning offset.** The radio tunes on an X.5 MHz grid (nf 2284 = 5470.5 MHz), so the signal arrives at -500 kHz; the Goggles 3's NCO moves it back, the N3 has none yet. The software resampler now shifts it by +500 kHz (`sw shift` in the `tuned` line; `cf=` in the 2 s line is the carrier the decoder sees, it includes the -500 kHz offset, so about -500 kHz when right). Tested 2026-12-20 15:04: `cf=-499kHz` steady, leftover about +1 kHz, so the direction is right. EVM did not change (bit 3 -16.1 dB over 195 samples, bit 2 -12.0 dB over 20), and the diagonal blocks are still there: the offset was not their cause. It cannot bring back what the radio's filter has cut: that filter sits on the LO, so the signal's lower edge is cut by about 2.1 MHz, the upper by 1.1 MHz.
3. [x] **(done 2026-12-20: the wide filter is in and measured: edge pieces -14 to -3 dB, `spectrum filter=wide` in every log; the EVM limit is the 4-bit samples, not the filter) Widen the N3 radio's filter (L1C patch).** Built 2026-12-20, not yet tested: the hook maps L1C ITCM through MPU region 15 as on the Goggles 3 (+40 B); `view/radio.c` `radio_n3_filter` searches 0x71000000..0x7104ffff for the LPF word, the skip word and the ChFIR word (at the 30720000 rate word - 0x78, else the only one within 512 B before it), checks the RC calibration, writes all three only if each is found once, and reads them back. Called after `radio_open`, before the first tune, unless the band is narrow. Log: `radio: filter: ...` and `open_ofdm: receive filter ...`. N3 fw 01.00.0900 (ITCM dump 2026-12-20, `OPENOFDM/l1c_itcm_71000000.bin`): LPF multiplier 0x7101259c (pointer before it 0x200009d2), cache-skip `movs r0,#0` halfword 0x710125c2 (+0x26, after `bne`, before `ldrh.w`), rate 0x71015a0c, ChFIR `bic.w r0,r0,#8` 0x7101599c between `ldr r0,[r4,#0x18]` and `str r0,[r4,#0x18]` (-0x70 from the rate). The first stream runs stock; 20 s in, the viewer switches to the wide filter, tunes 20 MHz beside and back, and restarts the stream. The 2 s log now has `open_ofdm: spectrum filter=stock|wide:` 16 pieces of 1.69 MHz, dB from the strongest. The fixed diagonal blocks: the Lux's 23.41 MHz signal through about 20 MHz of filter cuts the edge carriers in every frame. Port the Goggles 3's L1C ITCM patches (LPF multiplier, cache skip, ChFIR bypass) to the N3 by search, from the view with `CMD_READ_MEM` / `CMD_W32_BATCH`:
   - LPF triple `0x2000109e` / `0x0002127f` / `0x0001c2f0`; the skip word at +0x20 (hi `0xf8b1`, lo `0x2000`)
   - resampler triple `61440000` / `30720000` / `15360000`; ChFIR at resampler − 0x78 (hi `0x0008`, lo `f020`/`f040`)
   - patch only if each match is unique; otherwise change nothing and run as now
   - retune through the channel beside it so the radio takes it up
   - RAM only: undone on exit or reboot, nothing in flash
4. [~] **Isolate the N3 L1C 27 MS/s rate/NCO path.** Disabled (`N3_HW27_ON 0`) after a combined rate+NCO trial failed; the cause is not isolated. The tested N3 DSP front end instead converts its 30.72 MS/s input to 27 MS/s.
5. [x] **(done: ported and running, combined EVM about -14 to -22 dB; what is left is CPU room on the main CPU, item 12) Port the four-antenna combining to the N3's second core (CP), as analog PR #33 does.** PR #33 has `cp` = 1 for zv300 and combines all four there (`cp_mrc4.h`, ants `all` = 2); the user's N3 runs it fine. OpenOFDM's Goggles 3 quad mode (`bw5-27M-mrc4`: 30.72 MS/s ring of four antennas, `ap_mrc4` weights, CP polyphase to 27 MS/s, IQ66 out) to the N3: `caps.cp` = 1 for zv300, CP layout 2 from PR #33 (`hook/cp_hook.c`, `cp_hook.ld`, `cp_offload.h`), its frames within the N3's 16 KiB USB requests, 40.5 MB/s over USB (not measured on the N3). Brings 6-bit samples and rides through A2's fades (the 16:07 drop bursts: A2 down 16 dB). R0/R1's missing I/Q calibration (6) matters here: the R0/R1 test decides whether all four or A2+A3 (+ the better R). 2-3 test runs.
   - **Built 2026-12-20, to test:** `caps.cp` zv300 = 1, all four antennas (`N3_OFDM_ANTS` 0x0f), no antenna held back by name (DOUBT/SKIP removed at the user's word: A3's oddness may be this unit only). New `AP_MRC4_WHITEN` (N3 only): each antenna's own noise from the cross-correlations (|h_a|^2 = |R_ab||R_ac|/|R_bc|), weights for the most signal to noise; host test: an antenna with 7x the noise gets weight 0 (plain eigenvector: -6 dB, whitened: 14.9 of 15.3 dB ideal). Weights every 2nd frame (1.6 ms). Log: `mrc w=` per antenna (89 = one alone). Falls back to one antenna at 30.72 MS/s if the CP fails to start or USB loses > 1 %. Hook 24256 of 24576 B. 16:36 run: the hook and CP loaded and tuned `bw5-27M-mrc4`, then the goggles-side program died (`stack corruption detected`): the resampler's 4-at-a-time loop (`rs_polyphase_flush`) stepped wrong at a 1:1 rate (27 in, 27 out, only the 500 kHz shift), never reached before; fixed (`while (j >= up)`). 16:47 run: combined EVM -20.4/-21.5 dB (single -17), but 13.6 % of the samples lost to the ring (AP 19.9 + USB 5.3 cycles a sample; USB read the CP slots uncached since MPU R14 held the seize flag): no pictures, fallback to one antenna, which chose A3 by its meter (EVM -10.9). Fixed: seize flag moved into R15 (4 MiB, subregions ITCM + flag), R14 caches the CP slots as on the G3; fallback: an antenna measured 3 dB worse counts 12 dB less (IQP_F_DOUBT, by measurement, not by name); HUD bars for all four. Hook 24496 of 24576 B. 16:59 run: USB 5.3 -> 3.8 cycles a sample, still 12 % lost (AP 19.8 + 3.8, CP 20.9; the budget about 21): combined EVM -20..-22 dB, fallback again. Next build: the AP/CP split balances itself frame by frame (`g_mrc_dq`, logged `mrc ap=%`), weights every 4th frame (3.2 ms); the weights stat dropped for room (hook 24560 of 24576 B). If still short: 4-bit output from the CP (1 byte a sample instead of 1.5), or the CP working out the weights. 17:07 run: 3.6 % lost (from 12), 69-72 pictures per 2 s, EVM -22.6 dB, split settled at 45 %; 4788 frames per 2 s of 4949 needed (418 us a frame of 404): the gap the serial part, the cache invalidate and the weight update before the CP started. Next build: CP started first, cache and update while it works (update after the AP's half, for the next frame; on the G3 as well), `clock=` and `budget=` logged. Hook 24552 of 24576 B. 17:14 run: clock 625 MHz, budget 23.2 cycles a sample; AP 18.1 + 3.8 = 21.9, CP 21.5: both under it, still 3.4 % lost, 4811 frames of 4949. Cause: the forced 1 ms sleep every 16 busy frames (6.5 ms; the radio resets without any), which the 5 % to spare could not make up. Next build: every 64 frames while combining on the N3. Hook 24468 B. Space to win later: `pk_span66_2_ofdm27` and its caller (~0.5 KB) serve only the radio's own 27 MS/s resampler, off on the N3.
6. [~] **R0/R1 for OpenOFDM.** They read 0 only because the hook zeroes their meters (`pk_antenna_read_meters`, `N3_OFDM_ANTS` 0x0c): no stock I/Q calibration (cal 0/1 `iq re=2048 im=0`, PR #33 resets the stock one, a mirror as strong as the signal). Test build 2026-12-20: `apwr` all four raw meters; 20 s in, R0 alone 12 s, R1 alone 12 s, then diversity (`antenna test: R0 alone` ...). Then: their own I/Q correction if the mirror hurts, and into the choice and the combination.
7. [ ] **Gain control.** At close range the level jumps (gain from -19 to +15 dB in a run); check for front-end overload near the transmitter (-25 dBm) and back off sooner on the N3. **Per-antenna gain** (asked 2026-12-20): each input has its own gain register (`RF_GAIN_REG(i)`), but `n3_gain_write` writes one step to all four, at a stream's start or resume. Levels differ up to 18 dB between antennas (16:14 run). Little gain while one antenna is decoded (the hook's digital shift sets the 4-bit level), needed with the combination (5): do it there. The previous AP-hook build had only 20 B free (24556/24576); rebuild and confirm the 24 KiB limit after this test-only change.
   - **Test-only patch:** `test.txt` `gain4=1` enables independent 2 dB backoff from the N3 AP-MRC clipping mask, capped at 18 dB per antenna; it recovers one step after 1 s without clipping. It is off by default and only operates when the stream reports four-antenna MRC. The normal shared AGC remains the baseline. Verify on a bench against the same run with `gain4` off; do not use this as a flight configuration.
   - **Build:** `dev pack --dir=../dji-goggles-3-dangy-ofdm --platform=zv300` passed with Tinkerglass N3 commit `79b643f`; radio hook 24,564/24,576 bytes (12 bytes free), bundle `out/tinkerglass-mod-zv300.zip`.
8. [x] **Narrowband 540p60 on the N3** (closed 2026-12-20: not applicable here: the only camera is a Lux, wideband only; the code path exists, untested; reopen if a narrow transmitter turns up).
9. [x] **The second-core engines (`caps.s2`)** on the N3 (closed 2026-12-20: off by design: `contract.json` caps.s2 = 0 for zv300, compiled out of the hook, `view/load.c` refuses and `view.c` falls back to the E3T engine; the addresses are the Goggles 3's only and the N3's second core is ours for combining). What a port would take: item 13.
10. [ ] **ADB on the N3 from this PC**: `LIBUSB_ERROR_ACCESS` on the ADB interface (MI_08, WinUSB); the SD card log is the way around it for now.
11. [x] **Which physical antenna is A3 (bit 2)** (asked 2026-12-20). A3 often has 20-50x the others' power yet decodes worse (combined EVM -15.6 dB while it is the strongest, -20.6 with R1 strongest, 17:22 run); under the analog mod it shows no problem (analog needs only strength). Plan: a test with a still transmitter, the HUD's four bars and `apwr` logged each second; the user covers one antenna position at a time with a hand (or a finger on it) for ~10 s, in a fixed order, and says the order; the bar and `apwr` index that drops names each position. Then the antenna-by-antenna test (each decoded alone ~10 s: EVM, power, spectrum, share of its power that is the video signal) to tell interference near that position, overload, or missing calibration apart. Never exclude or weight an antenna by name: the combination judges each by its measurements. **Position answered (2026-12-22):** already covered by hand one by one on 2026-12-19 and recorded in `contract.json` (`ants`): bit 3 = A2, left outside; bit 2 = A3, right outside; bit 1 = left inside; bit 0 = right inside. This holds for the normal (E3T) receiver. Why A3 decodes worse stays open in item 2.
12. [ ] **CPU room on the goggles' main CPU** (2026-12-21). Measured (decoder-load line):
    - eq about 80-91 % of core 2 (of that, the channel fits about 10 %); tracker 57-68 % of core 1; rot about 22 % of core 3; the picture thread (decode and the software stretch from 960x720 to 1920x1080: the panel has no scaler) about 57 %, on any core.
    - Where the resampler (the main thread) was put, and what happened:
      - any core: `qdrop` about 0.9/s in bursts (`feq=64`), `lag` 14-27 ms (07:39 run, the best so far);
      - cores 0+1: it held up the tracker, `qdrop` 1.9/s, `lag` 7-22 ms (07:56);
      - core 0 alone: `qdrop` 0, but `lag` 23-36 ms all through, `rlost` 50k-125k samples every few seconds, a picture cut short every 2 s (08:02). Something above it runs on core 0 (interrupts, or DJI's real-time threads).
    - Now: back on any core, and the `cpu` lines (`view/cpu_account.h`) log where all the time goes. Built, not yet tested.
    - Next, by what those lines show: move busy interrupts off our cores; move DJI's real-time threads that sit on them; or do less work (a lighter equalizer step, a cheaper stretch, in the end the DSP engine, item 13).
13. [~] **The DSP engine on the N3.** 2026-12-22: the 4-antenna engine runs with our own L1C and gives a picture (test only, `test.txt s2_live=1`; open: items 14 to 22). The 2-antenna engine stays Goggles 3 only. The first assessment (2026-12-21) follows. Upstream ccef188's `DSP` / `DSP 4 antennas` (earlynerd's) replace the radio's AP and CP firmware (`ap_ofdm`, `cp_ofdm`), keep DJI's L1C, boot the CEVA-XC DSP, and stream demodulated cells over their own USB device (1209:5332). The main CPU would then do only framing, OSD and the picture.
    - Carries over: the boot chain (reset, LK fastboot, console: the same one that loads our hook on the N3), the chip, and the DSP kernels.
    - Blocker 1: about 160 fixed addresses from the Goggles 3's DJI radio firmware: `s2_l1c_amt.h` 61, `ap_ofdm.c` 38, `view/load.c` 21, `cp_ofdm.c` 16, `s2_ipc.h` 11, `s2_dsp.h` 11. Each must be found again in the N3's L1C (01.00.0900), by searching with the hook as `radio_n3_filter` does, and dumped to the SD card (ADB does not work, item 10).
    - Blocker 2: the G3 S2 path expects a 27.000 MS/s demodulator input. The N3's combined rate+NCO trial failed off-channel, but did not isolate whether the rate patch itself is unsupported. The N3 FE27 path already converts 30.72 to 27 on the DSP; integrating that with S2 or validating the N3 L1C rate path remains open.
    - Blocker 3: the 4-antenna engine is unfinished, and the 2-antenna one loses the picture earlier on a weak signal (simulated): against the range goal.
    - Blocker 4: gone: the merge `5f238d3` brought in upstream's engines (`ant4/`, `dsp_rpc4.bin`, the new `ap_ofdm.c`).
    - Plan, phases and gates: [N3-DSP-MIGRATION.md](N3-DSP-MIGRATION.md).
    - Estimate: weeks, and many RAM tests (no flashes). Not before the `cpu` lines show the main CPU cannot be freed otherwise.

Calibration read on 2026-12-20 (`cal N`): bits 0 and 1 re=2048 im=0 (none); bit 2 (A3) re=1859 im=-100, taps `01ff0005 0005ffeb`; bit 3 (A2) re=2088 im=-31, taps `005effec ffec01ca`. Bit 2's EVM stays near -11 dB whatever its power (100k to 1.9M), so a fixed distortion, not noise.
14. [ ] **DSP engine: which physical antenna is which lane** (skipped 2026-12-22 at the user's word, not needed for a picture). Cover test: log the four lane levels once a second for 60 s while one antenna at a time is covered for 10 s (`test.txt` `s2_iq = 2`, not written). Needed before per-antenna factory trims and I/Q trims (they would go to the wrong lane), and to prove the chip swap. A3 read about 27 dB below A0; the stock path showed a similar spread. A way without new code: `s2_iq = 1` logs each lane's level once per channel open (`s2 iq check: … antenna N: rms … dB`), so open the channel five times: nothing covered, then one position covered each time.
15. [ ] **DSP engine: noise floor, VTX off** (not run): `s2_iq = 1` with the VTX off, 36 dB.
16. [ ] **DSP engine: half-screen flashes** (first and second picture runs, 2026-12-22). Not known whether normal reception flashes too: compare at the same spot with `s2_live` removed. Two leads, neither proven: symbols kept although they look like no picture (`kept=`, up to 451 in 2 s), and the flip moment drifting across the screen's refresh point (`flip=`).
17. [ ] **DSP engine: analog DC calibration does nothing on the N3** (`s2_dcoc = 1`: valid mask 0). Off until understood: other registers, the measurement not seeing raw DC, or a wrong lane-to-chip map. Looked into 2026-12-22, none of it proven:
    - the DC before calibration was 11 to 17 units, about one ADC step (16 units), so there was little to remove, or switching the digital removal off did not take effect;
    - the gain was 12 dB;
    - the calibration writes banks 5 and 6, the cold init writes banks 5 and 7 (would concern antennas 1 and 3 only);
    - the chip swap is applied in the calibration, the lane-to-antenna order still needs the cover test;
    - the digital DC removal is on, so this is probably of low value.

    Diagnostic run 2026-12-22 (`s2_dcdiag = 1`, 5880 MHz, VTX off): there is next to no DC to remove. At 12 and 36 dB, with the digital removal on or off, the DC is 0.1 to 0.7 ADC steps per value, except antenna lane 3 with the removal on (up to 2.0 steps, not explained). Registers 0x4e to 0x51 of banks 5, 6 and 7 move it by at most 0.4 steps, which is the scatter of the measurement. So the calibration's "valid mask 0" is expected on this unit, and `s2_dcoc` stays off. Not shown: that these writes reach the registers (no read-back), and behaviour on other channels or at higher temperature.
18. [ ] **DSP engine: no signal level in the HUD** (it showed -107 dBm with a clean picture). The AP's band power does not follow the signal. 2026-12-22: on the N3 the HUD now shows `-- dB` and no level bars or gain instead of the false number; not yet built. A real level needs the radio's per-antenna peak and gain in the stream (the AP measures both; `reserved` in the symbol packet is free), so an N3 AP image. Our NDK build of `ant4/hook/ap_ofdm.c` is 142820 bytes against the tested image's 138972, so that image needs its own test. The Goggles 3 is unchanged and, going by the code (not seen on one), its number is wrong too: the band power is taken after the radio's AGC, the mod takes off the gain the channel started with, and the scale is not a sample peak. There `DSP` is the default engine and `main` computes it the same way. Left open 2026-12-22; to report upstream (not written yet). **Built 2026-12-23, not yet run on an N3:** the N3 by default loads `ap_ofdm4*_lv.bin` (target `n3level`: the nine AP images it can pick, each of which the NDK r28 build reproduces byte for byte, plus each antenna's peak and gain in `reserved`); `test.txt` `s2_level=0` goes back. The HUD then shows the strongest input. The dBm formula is E3T's and is not calibrated for this peak; check that it falls with distance.
19. [ ] **DSP engine: 5 minute locked run** (skipped 2026-12-22): covered by the 10 minute stability run.
20. [ ] **DSP engine: which calibration value goes to which antenna position on the goggles.** Map each factory gain trim (in `amt.bin` order), DC and I/Q value to a lane and each lane to a physical antenna position, with the cover test of item 14. Until then a trim may be applied to the wrong antenna.
21. [ ] **DSP engine: noise bar at the bottom right** (2026-12-22, deferred by the user): solid for some seconds, flashes, goes, and repeats. It fits the log's `pics=` count of pictures ending a few cells short, which cycles between 0 and about 100 per 2 s; missing cells are zero-padded in `decode_row_ycbcr()`. Not proven. A `short picture:` log line records how many cells and symbols are missing. First log: typically 560 of 334800 cells missing with 7 symbols not taken; now the positions are logged. Trial run 2026-12-22: short pictures fell from about 30 % to at most 1 % (one logged, at the start, in about 5,800 pictures), and the corner noise still came and went with no cells missing. So missing cells are not its cause. The longer wait stays. Next: the same channel on E3T (s2_live=0), to see whether the noise belongs to the DSP engine.
22. [ ] **After the merge of upstream's v0.2.3 draft (2026-12-22)**: both goggles compile and the host tests pass except `s2_stop_test` and `conceal_test`, which fail on upstream main too. Run on an N3 with the DSP engine (`s2_live=1`): the merged radio programs (`ap_ofdm4.bin`, `cp_ofdm4.bin`) and `l1c_ofdm4n.bin` gave a picture. Not yet run on an N3 since the merge: E3T, and the HUD change of item 18 checked on screen.
23. [ ] **This branch does not build with tinkerglass `v0.4.0`** (found 2026-12-22): `contract.json` has per-goggles values, which v0.4.0's contract schema does not allow (`/radio/start_slot must be string`). Upstream `main` uses plain values. Both goggles build with commit `79b643f`. Before a push: decide whether Goggles 3 users move to that commit (change README, INSTALL, AGENTS) or the contract is split so that v0.4.0 still works.


24. [~] **Built 2026-12-23, not yet run on an N3** (`s2_plain=1` in test.txt for the plain images). **DSP engine: port the weights that follow** (2026-12-23; the requirement is the Goggles 3 design). The N3 always loads the plain images, so the **Weights** setting does nothing and **Glitch cleanup: Hide (cells)** and `rx_log` do not work. Make the N3 choose images as the Goggles 3 does (`ofdm_dsp4_images`, `dsp_rpc4d.bin`, default `Faster`), with a `test.txt` line back to plain. `cp_ofdm4.bin` is already the same as `cp_ofdm4f2.bin`; `ap_ofdm4f2.bin` is built from the same `ant4/` source. Never run on an N3. The Goggles 3 stays as it is.
25. [ ] **DSP engine: gain too jumpy** (2026-12-23). Saved run at 5880 MHz: 1574 gain changes in about 97 s (16 a second), EVM -26 to -12 dB; not shown that one causes the other. Steps up to +10 / -12 dB from one short reading, again after about 40 ms. Idea: average before raising, small upward steps, keep the fast drop on overload, N3 only. The N3 runs the loop in `ant4/hook` (thresholds read in `ant4u/hook` are the same; the rest not compared). Do item 24 first. Possible check: gain lock (`--gain-hold`, would need a `test.txt` key) or per-antenna gain in the 2 s log line.
    - Standard receiver practice, "fast attack, slow decay": cut the gain at once on overload, raise it slowly on a weak signal. Also usual: average the level before acting (the loop does not), a no-change band (it has one, about -5 to +4 dB around the target), a settle time after a change (40 ms), and holding the gain during a packet, as Wi-Fi does (it does not).
    - Catch on a moving aircraft: if the rise is too slow, the picture may break up after a sharp fade. Tune the rise rate on real runs. Starting point, untested: raise only when the average over about 40 ms is weak, 2 dB a step (3 or 4 if fades break the picture), overload drop and signal search unchanged.
26. [ ] **DSP engine: antenna A3 weak** (2026-12-23). Same run at the end: gain A0 +21, A1 +25, A2 +27, A3 +41 dB; combining share 64 / 50 / 120 / 20 of 255. One run only. A2/A3 are the user's own antennas: check A3's connector, swap with A2, see whether the weakness follows the antenna or the port.
27. [ ] **DSP engine: factory gain trims** (2026-12-23): compare one run without and one with `test.txt` `s2_trim=1`, same channel and positions, closing the channel after each. The Goggles 3's default engine does not turn them on either (read from the code), so this is an experiment.
28. [ ] **DSP engine: radio setup program differs in base** (2026-12-23): the N3's L1C is built from `ant4u/`, the Goggles 3's `DSP` from `ant4/`. What that changes has not been compared.

## Reading the log

The 2 s line `open_ofdm: <MHz> ant=… usb/2s=… ovr=… rlost=… qdrop=… … locked=… mode=… frames=… evm=…dB … apwr=a0,a1,a2,a3 … feq=…`:

| Field | Good | Means |
|---|---|---|
| `usb/2s` | about 3750 | 16 KiB frames from the radio in 2 s (30.72 MS/s) |
| `ovr`, `rlost` | 0 | samples lost in the radio or its ring |
| `qdrop` | not growing | frames dropped because the decoder's queue was full (CPU too slow) |
| `feq` | well under 64 | the decoder queue's fill at most (64 = full, `FE_Q_SLOTS`) |
| `lag` | a few ms | how far the resampler (the main thread) is behind the radio's reader |
| `locked`, `mode` | 1, the VTX's mode | the decoder has the signal |
| `frames` | +120 every 2 s at 60 fps | whole frames decoded |
| `evm` | -18 dB or lower | decode quality; -11 dB and above is noisy |
| `apwr` | | power per antenna (bits 0..3); 0 = not used |

Also logged: `decoder f16/f32, resampling here/none` at the start, and each `antenna switch a -> b`.

The decoder-load line: `track`, `rot`, `eq` (with `fit`, the channel fits, as part of eq) as % of one core, and `track waits` (the tracker waiting on the equalizer).

With `OPENOFDM/test.txt` on the card, every 4 s, the `cpu` lines (`view/cpu_account.h`, on a normal-priority thread of its own). The first set after the start counts since boot: skip it.
- `cpu cores`: each core's busy %, and in brackets user, kernel, irq, softirq.
- `cpu ours`: each of our threads as % of one core, `@` the core it last ran on. Names: `oo_radio` (reader), `main/resample`, `oo_track`, `oo_eq`, `oo_rot`, `oo_pic`, `oo_pichelp`, `oo_key`, `oo_tee`, `oo_later`, `oo_hud`, `oo_cpu`.
- `cpu others' threads`: the 6 busiest threads outside the mod, as process/thread, `@` core, `pol` 0 normal, 1 fifo, 2 rr, and the real-time priority. `pol1` or `pol2` on cores 0-3 takes a core from ours.
- `cpu others' processes`: the 5 busiest processes and the rest together.
- `cpu irqs per s`: the 4 busiest interrupt sources (50/s and up), with the rate on each core.

## 2026-12-20 15:38 run: the filter works, the 4-bit samples limit

- Wide filter switched in mid-run: `spectrum filter=stock: -18 -14 -3 ... -4 -14 -18` became `filter=wide: -23 -3 -1 ... -1 -3 -23`. The edge carriers (pieces 1 and 14) came up from -14 to -3 dB.
- EVM did not improve (bit 3: -16.3..-17.2 dB stock, -14.2..-15.3 wide), and more frames dropped.
- Model of the 4-bit IQ44 quantizer (saturating, cell centres), sigma in steps: 2.0 → 16.8 dB, 3.0 → 19.4 (best), 4.1 → 16.3, 5 → 13.1, 7 → 8.9. The hook's IQ44 OFDM level was peak 9.5..23.75 steps (target 19 → sigma ~4..7): the EVM floor.
- Changed `iqp_pick_shift` (view/iq_pack.h, the hook's too) for IQ44 OFDM: peak 6..14 (hi 12, hysteresis +2). Logged now after the spectrum: `q44 rms= clip=% sh= peak=` (rms of the 4-bit values in steps, % at -8 or +7). Built, not yet tested.
- If 4 bits stay the limit: 6-bit samples (IQ66) need 46 MB/s at 30.72 MS/s, too much for the N3's USB; at 27 MS/s (the radio's own resampler, to-do 4) 40.5 MB/s, borderline.

## 2026-12-20: to-do 4, the radio's 27 MS/s resampler and NCO (built, not yet tested)

- 15:44 run (4-bit level fixed): `q44 rms` 2.7..2.9 steps, clip 1.4..2 % (as the model wants); bit 3 EVM -17.8 dB with the stock filter (was -16.3). The user saw a perfectly clean picture for 2 to 3 s at a time.
- Bias against bit 2 raised to 18 dB (`N3_OFDM_DOUBT` 6): its meter reads 3 to 15 times bit 3's and its noise floor beside the signal is 11 dB higher; bit 3 decoded at -16 dB with 1/145 of bit 2's level.
- Wide filter from the start (`FILTER_AB_ON 0`).
- Experimental 27 MS/s path (not validated on-channel): `radio_n3_hw27` writes L1C's bw=5 rate word (0x71015a0c) 30720000 -> 27000000 and patches the NCO step code at 0x7101644a (found: `221f 4628 xxxx` + bl;bl + `6760 6c70 67a0`, stock `f030 ff1d f030 fc33`) -> movw/movt r0 0x0084a9fa (+500 kHz at f_ADC 247 MHz). An explicitly enabled build could select IQ66 at the 27 MS/s format when the rate word reads 27000000. Only with the band set to wide; no software shift then.
- Back to 30.72 by itself if the hook does not take it or more than 1 % of the samples are lost to the ring 6 s in (USB too slow). Log: `radio: filter: nco`, `radio: hw27 on`, `27 MS/s resampler and NCO on`, `27 MS/s after 6 s: x % lost`, `tuned ... bw5-27M-hw66`, `cf=` (about 0 if f_ADC is 247 MHz, about +59 kHz if 221).
- Hook 24532 of 24576 bytes.
- 15:57 run: patch found and written (`nco 1 at 7101644a`, `hw27 on`), then `radio stream failed before first frame`, no frame at all; clean exit, stock firmware restored. The reader said nothing about why (a refused start and a missing answer were silent). Next build: `radio: stream answer missing/refused/garbled ...` and `radio: stream frame i of n did not come`, and the modes tried in turn when one does not stream: rate+NCO (3), rate alone (1, software shift at 27 MS/s), NCO alone (2, 30.72 MS/s, no software shift), stock (0). Log: `trying mode N`, `now rate ..., nco ...`.
- 16:02 run: mode 3 applied the rate and +500 kHz NCO patches together. The stream was refused (`status 00092aa0: fmt 9 IQ66_27M, n 10912`) because `n3_clean` found the radio off-channel. Later `CMD_TUNE` replies reported `cur=2695` for requested nf 2694 (5880 MHz). This is a tune mismatch, not evidence that the command hung; the combined test does not identify whether the rate patch, NCO patch, or their sequencing caused it. Rate-only and NCO-only modes were not tested. Keep HW27 disabled pending isolated tests.
- 16:07 run (27 MS/s off, wide filter from the start, DOUBT 6), 72 s on R7: the best yet. 257 dropped frames (3.6/s; the stock filter run had 8/s), EVM -16..-18 dB on bit 3, ovr 0, rlost 0, qdrop steady (20, all at the start), cpu 11.2 ms. The drops come in bursts with the signal: apwr bit 3 from 5.3M down to 117k (-16 dB), pk 133..195, pic/2s 45..50. Still 3->2->3 bounces of a few hundred ms (EVM -10.8 on 2).
- 16:14 run, the R0/R1 test: all four meters read real levels (R1 often the strongest). Alone, R0 decoded at -14.8..-18.9 dB (cp 1.00), R1 at -15.6..-17.4 (cp 0.99), A2 in the same run -14.7..-17.7 (cp 0.95): the missing I/Q calibration does not hurt. Some fades took all four down at once (apwr 7k..160k), others only one (R1 at 434k with R0 2.3M and A3 3.6M: 67 drops). **R0 and R1 now in the hook's choice** (`N3_OFDM_ANTS` 0x0f, A3 still 18 dB down), test off. Built, not yet tested.
- 16:20 run, R0/R1 in the choice: **85 drops in 74 s (1.1/s; 3.6/s with A2 alone, 8/s with the stock filter)**, never fewer than 108 pictures in 2 s (was 45 in fades), EVM mean -17.3 dB (R0 -17.6, R1 -17.4, A2 -17.1), 93 switches between R0, R1, A2 at no visible cost, A3 never taken, ovr 0, rlost 0. The drops left are spread one or two at a time: the 4-bit samples and one antenna at a time. Next: 5.

#### 2026-12-20 17:22 run (sleep every 64 frames)
- Ring loss 0.27 % in the first 6 s, then none; 4949 frames per 2 s (full rate); about 100 pictures per 2 s.
- EVM -20 to -22.6 dB when the signal is strong, -12 to -15 dB in weak stretches (gain 24 dB). From frame ~1800 the
  spectrum has a spike at 0 Hz, 5 dB over the carriers: leftover DC. Combined, each receiver's DC offset is weighted and
  the weights change every 1.6 ms, but the decoder's DC average spanned 9.7 ms.
- After 51 s the second core never finished a job; the AP gave up after 40 ms, the restarts fell back to fmt 6 and the
  stream was lost.
- Next build: DC average over 0.6 ms when combining, `dc=` on the spectrum line; after a stream failure, the second core's
  page is logged (jobs, idle loops, done/asked); sleep after 16 frames while under 1/4 of the ring is unread (64 only
  when behind); AP-side IQ66 packer left out on the N3 (dead there) for room.

#### 2026-12-20 17:34 run
- Stream lost after 8 s. The second core's page: job 18626 asked, 18625 done, its idle count still over 200 ms. In the
  fallback (fmt 6) the AP stopped too, and the page no longer read.
- Theory: the control page turned cached on the second core (the radio's firmware putting its own MPU regions back over
  ours), so its writes stayed in its cache and it read a stale request. Next build: it cleans and invalidates the page's
  lines every pass (no-ops while uncached) and reports its R13 and MPU_CTRL now and the firmware's R10/R12/R13 at start;
  the failure line shows them and the stuck job's arguments. cp_hook.bin is now 6912 of 6912 B: no room left there.

#### 2026-12-20 17:45 run
- Ran 90 s (222636 frames), then the second core stopped again the same way: job 221330 asked, 221329 done, every count
  still. Its R13 was still 0x13080017 and the MPU on; the radio firmware had no regions 10/12/13 of its own. So not the
  cache: that change is out again. No common trigger in the windows before the three stops (gain 9..29 dB, any antenna,
  strong or weak). After it, the AP stopped too within a second (fmt 6: 12 frames, then nothing).
- Next build: on its own stack (1536 B in its RAM, only if above the idle task's, for FreeRTOS's overflow check), not
  the idle task's; a fault recorder in the vector table's HardFault/MemManage/BusFault/UsageFault entries (where the
  table is in ITCM): exception, CFSR, HFSR, PC, LR, BFAR, MMFAR on the page, in the `second core: fault ...` line. No
  fault there with the counts still: a stalled bus access, or an interrupt or task that holds the core. The 2 s log also
  has the goggles' thermal zones (`temp`), against heat.
- Noise in the same run: EVM by reference antenna R0 -14.9, R1 -20.0, A3 -12.2 dB (178 windows). Strong windows with A3
  ahead stay near -12 dB, so A3's path has a fixed impairment rather than noise: see 11, and its own I/Q statistics next.
- Same build, for the noise: each antenna's I/Q balance after the radio's calibration, from the combination's blocks
  (`ap_mrc4_cov`, N3 only, +200 B, hook 24204 B): `open_ofdm: iq by antenna (records): R0 dc=I,Q gain=dB ph=deg img=dB
  ...` every 2 s. img is the mirror image left, dB under the signal: near -15 to -20 dB on one antenna explains its
  -12 dB EVM; then our own correction into its calibration registers (cal +0x10), all four, no CPU cost.

#### 2026-12-20 17:57 run
- Did not start: right after the load the first tune (park) did not answer, `its search does not follow us`, never
  seen before. New in that build at the load: the CP on its own stack, and the CP writing its fault entries into the
  vector table. Next build: the vector entries go in at the first stream's start instead (with `rsv_cp[1]` 0xbe000000
  while it does it); a failed park logs the tune's answer and the CP's page (`radio: park failed; second core: ...`).
  The CP's one-antenna op (`CP_OP_OFDM27_IQ66`) is out on the N3, never asked there: cp_hook.bin 5392 of 6912 B.

#### 2026-12-20 18:03 run
- Did not start either: the first stream was refused (`n3_clean`: no clean start on the channel), then every tune
  `status=0xe0000003`. Both failed builds wrote the CP's fault entries into its vector table (17:57 at the load, the park
  failed; 18:03 at the first stream's start, the tunes failed right then); the build before (17:45) did not, and ran.
  Taken: that write stops the CP (its MPU or the table's memory), and the radio's tuning needs the CP. Out again: no
  fault recorder. Kept: the CP's own stack, the `iq by antenna` line, temperatures; new: `rsv_cp[1]` = 0x10b00000 | op
  while a job runs, so the failure line says whether the CP stopped inside a job or between jobs. cp_hook.bin 5248 B.

#### 2026-12-20 18:09 run
- Started (no vector write): ~12 s of 720p60, EVM -20..-22 dB, then the CP froze **between jobs** with its idle counter
  still too (not in our job: the core is not running our loop at all), and the radio after it.
- `iq by antenna`: image rejection R0 -41..-55 dB, R1 -32, A2 -32, **A3 -22..-27 dB** (gain +0.8..1.3 dB, phase up to 5 deg):
  A3's I/Q is the worst, a fix for it (and the rest) in the radio's per-antenna calibration is possible. A2's apwr in the
  signal: 30x..1000x below the others (noise alike): A2 hears almost nothing of the camera -> to-do 11.
- Temperatures empty: no thermal_zone readable; now hwmon too.
- Next build: the CP's cache flush by its real size (CCSIDR, logged as "cache" on a freeze), was 4x64 lines fixed;
  tests on the card: OPENOFDM/test.txt (cp=0, ant=N, ant_test=1, filter_ab=1), no new build for each.

#### 2026-12-20 18:16 / 18:17 / 18:19 runs (one flash, test.txt)
- cp=1: froze after ~10 s, between jobs, as before. CCSIDR f007e019 = 4 ways x 64 sets x 32 B (8 KiB): the old flush
  was right, the cache is out as a cause.
- cp=0: over a minute, no crash. ant_test: no crash. **The freeze needs the second core.**
- In diversity, A3 decodes -11 dB against R0/R1 -17.5 dB though it has the strongest meter; A3 and A2 are the antennas
  with a stock start-up calibration (taps, I/Q), R0/R1 have none. Suspect: DJI's calibration does not fit our mode.
- Next build: test.txt `cal=0` (identity taps and I/Q on all four, alike), `cpmode` 1 (CP interrupts off) / 2 (slower
  polling); the freeze line now says how the CP's loop was entered (IPSR, CONTROL, PRIMASK, BASEPRI).
- The CP's loop is entered from a patched `wfi; b .` at 0x70004118 (not FreeRTOS's idle task).

#### 2026-12-20 18:27..18:34 runs (one flash)
- Baseline cp=1: froze ~10 s, now **inside** a job (op 5) twice; the CP's loop runs in thread mode, MSP, interrupts on
  (entered 00000000): no RTOS idle task, the CP's firmware works from interrupts.
- cpmode=1 (CP interrupts off for good): stream refused, tunes 0xe0000003: **the radio needs the CP's interrupts**.
- cpmode=2 (slow polling): 1.43 % lost, fell back to one antenna: no answer.
- cal=0 had no effect: the applied correction is L1C_CAL_RESULT (+0xa4/+0xa8), written by the hook's tune. Moved there.
- Each antenna alone (cp=0): R0 -16..-18, R1 -14..-16, **A3 -10..-11**, A2 -13..-18 dB EVM. A3 is worse alone too,
  while its meter is often the strongest: weights by power (MRC) give it the most say -> to-do: weights by each
  antenna's measured quality (pilot SNR), no antenna named.
- Next: cpmode 1 = interrupts held off only during each job (MPU switch, cache window, flush), 2 = ring read without
  R10's cache window: suspect a CP interrupt reading the shared RAM through our cached window.

#### 2026-12-20 18:42..18:44 runs
- cpmode=1 (interrupts off in each job), cpmode=2 (ring not cached), cpmode=0 cal=0: **all froze at 10..12 s**, now
  between jobs, the CP page unreadable after. cpmode=2 froze even after the fall back to one antenna, with no job
  pending: neither our cache window nor the interrupts during a job. Combined EVM before the freeze -19..-21 dB.
- PR #33's CP loop (never asleep) is the same as ours and runs on this N3; what differs is memory: our output slots
  0x611d0000..0x611effff (128 KiB), PR #33 only 0x611f0000..0x611fdfff. **Moved the N3's slots there** (2 x 24 KiB,
  `cp_offload.h`; AP R14 64 KiB at 0x611f0000, subregions 0..5). Goggles 3 unchanged. Not yet tested.

#### 2026-12-20 20:5x: fault recorder, second try
- Runs 18:42..20:2x with the slots moved (0x611f0000): cp=1 froze every time (cpmode 0/1/2, cal 0/1); cpmode=2 stopped at
  exactly 12148 jobs in two runs, so a count, not timing. No fault record exists yet: the two earlier recorders wrote the
  stock vector table and stopped the core.
- New build: the table is copied to the control page (0x611ff800), VTOR points there (first job), entries 3..6 note the
  first fault at page +0xe00 and then run the stock handler. The AP log has `second core: fault ...` (exception, CFSR,
  HFSR, PC, LR, BFAR, MMFAR, SP, xPSR, old and new VTOR). cpmode +4 turns it off. cp_hook.bin N3 5704 B, G3 unchanged.
- Expect: fault 0 and VTOR moved = a stall, not a fault (bus access, interrupt that never returns). Fault set = PC says where.

#### 2026-12-20 21:1x: record on the N3
- The N3 has no Record button and the joystick's up/down are the channel while OpenOFDM shows video (left/right/OK went
  to DJI's UI, which showed nothing). Now OK (code 28, event0) is claimed in the lease (N3 build only, `TG_CAPS_CP`) and
  toggles the recorder: view.c key thread -> `record=` in the status file -> entry.c worker -> RecordManager (the path
  of the radio switch). Log: `open_ofdm: OK key: record start|stop`, then `recording: start (by 100, was 1): 0`.
- Default for the N3 is now no second core (cp=1 in test.txt turns it on); see the fault-recorder entry above.

#### 2026-12-20 21:2x: interrupt counter run
- With every vector hooked (cp_irq_h) the core froze at the FIRST job, not after ~12k: the measurement changed it. Not installed now.
- It did show: only 2 interrupts were taken (SysTick, then PendSV = a task switch away from our idle loop), then none, no fault.
  So the stock firmware's next task never gives the core back (or holds interrupts off), and the AP can no longer read the page.
  Not a crash in our loop. Second core parked: single antenna is the default, test.txt `cp=1` turns it on.
- Record on N3 works: OK key -> DJI_0003.MOV (39.6 MB).

#### 2026-12-20 21:3x: timer tick off on the second core
- Main-core-only combining: the CP's job was 236k cycles for ~55 % of a frame; the whole combine ~430k cycles against ~140k per frame (27 MS/s): ~3x too slow. Not possible.
- Theory: the freeze follows a SysTick + PendSV task switch away from our idle loop (never back, ~12148 jobs). Now the CP loop switches SysTick off at the first job (cpmode bit 3 = 8 leaves it on). test.txt: cp=1, cpmode=0.

#### 2026-12-20 21:5x: what OpenN3Display does (it runs a CP hook on this firmware, 01.00.0900, 5-minute runs)
- Same idle patch (0x70003bc4/bc8), same MPU R10/R12/R13 and cache handling as ours. Differences: its loop spins only while the
  AP says active_hint and else sleeps in wfi (DJI's tick wakes it); ours never slept (TG_CP_LAYOUT 2 skipped the wfi, since
  "nothing wakes it"). Its job is 15.36 MS/s, ours 27 MS/s four antennas (~94 % of the core).
- Now cpmode 0 = its way (spin while active, then wfi, tick on); cpmode 16 = the old never-asleep (with 16 and not 8 the tick is
  switched off); 8 = tick on. The stack switch in cp_hook_idle does not happen on the N3 (stock SP 0x2003xxxx is below ours).
- Docs: AnalG3N findings (sdr/sparrow2-architecture.md, sparrow2-firmware-map.md: the CP is the MAC/RRM core, IPC to L1C/AP),
  OpenN3Display docs/ANALOG_RESEARCH.md section 10/11.

#### 2026-12-20 22:0x: correction + PR #33
- Correction: the stack switch in cp_hook_idle DOES happen on the N3 (g_cp_stack is at 0x611fe000+, above the stock SP 0x2003xxxx). The core ran on our 1536 B stack,
  which DJI's interrupt handlers use too. Analog PR #33 (tinkerglass-mod-analog, N3, MacieGx) puts its stack at 0x611ff000 down, 2 KiB, "the idle task's may be small", and
  runs never-asleep on this N3. Now our stack is 2816 B (the page's room); default loop = never asleep as PR #33; cpmode 16 = wfi when idle (OpenN3Display); 8 = tick off.

#### 2026-12-20 22:5x: gaps
- Run with the 2.75 KB stack froze after ~90 s (was 10-15 s), at a weak signal (1 bar; apwr 11k vs 2.7M). Checked the combining code: no data-dependent loops on the CP, weights and divisions are on the AP.
- Now: every 8th job the CP sleeps (wfi) until DJI's next tick, so its own work gets a turn. cpmode 32 = no gaps. Other idea, if this changes nothing: DJI resets/reloads the CP on a bad link (page unreadable after = not just a hung loop).
- Result of the gap run (21:21): 20.15 % of the samples lost to the ring in the first 6 s, frames=0, fell back to one antenna. Sleeping every 8th job costs too much. Gaps are now only with cpmode=32; default is the 90 s build (2.75 KB stack, never asleep).

#### 2026-12-20 23:xx: 8 KiB stack above the output slots
- g_cp_stack now 8 KiB at 0x611fc000 (linker region CP_STK, N3 only; range PR #33 uses), .bss alone in the 0x611fe000 page. Its unused part is filled with 0xa5a5a5a5 at start;
  every 256 jobs the CP writes the free bytes to 0x611ffc00 (CP_IRQ_CNT[0]); radio.c logs "second core: stack free N of 8192 bytes" with the freeze diagnostics.
- Gaps (every 8th job a wfi) cost 20 % of the samples (21:21 run): only with cpmode=32.

- 2026-12-20 ~22:00: the 8 KiB stack run froze again; the log said 7792 of 8192 bytes free, so the stack peaked at about 400 bytes: the stack is NOT the cause. Source reverted to the 2816 B stack in CP RAM (no CP_STK region, no high-water mark). Not built.

#### 2026-12-20 22:xx: the freeze is a CP stall at a collapsing signal, then DJI resets the radio
- Run of 54 s (3246 frames): stream timeout (usb errno 110), CP page readable once: counters frozen, "stopped inside a job", no fault, no interrupts; about 1 s later the USB device was gone (errno 19): the radio was reset (which is why the goggles recovered). `apwr` fell from ~20000 to 928, pk 64, EVM -20 to -13 dB just before: third run in a row at a collapsing signal. Stack ruled out (7792 of 8192 B free).
- Weak-signal mode built, tested, REVERTED: at the next freeze the signal was strong (EVM -22 dB, apwr ~500000), 0 solo frames; the weak-signal link was a coincidence. The freeze is random (12..90 s), CP halts (between jobs or inside one) with no fault, then DJI resets the radio.

#### 2026-12-20: review of what in the CP hook could stop the core (no build yet)
- Not the cause (tested): stack size/place, the vector-table move (cpmode 4 skips it: froze at ~20 s, stock VTOR is 0x0), weak signal, timer tick, gaps.
- Open suspect: CP MPU R12 makes all 512 KiB 0x61180000..0x611fffff write-back cacheable (as PR #33), but our own memory is only 0x611f0000..0x611fffff (slots, .bss, stack, page). DJI's data in 0x61180000..0x611effff (maybe polled flags or mailboxes written by the main core) is then cached stale; a DJI task of higher priority spinning on such a flag would starve our loop (frozen counters, no fault), and our per-job cache flush hides it until the timing is wrong. Fix to try: R12 only 64 KiB at 0x611f0000 (RASR 0x0303001f).
- Other differences from PR #33: R12 is WB no-WA here, WB-WA there (0x030b0025); we never sleep (wfi) when idle; our CP load is ~94 %.
- Tested 64 KiB R12 (RASR 0x0303001f): froze at ~30 s (frames=1857), same sequence (errno 110, CP "stopped between jobs", no fault, errno 19). The cached range is not the cause. The log shows cpmode 8/16/24 were never run on this N3.
- 2026-12-20, at the user's word: combine only R0 + R1 (`AP_MRC4_SKIP 0x0c`, `N3_OFDM_ANTS 0x03`, N3 only). The kernel still reads the ring's four antennas, so the CP/AP load is unchanged; the weights of A2/A3 are 0. Built, not tested. 64 KiB R12 reverted.

#### 2026-12-20 evening: single antenna done better, two antennas combined on the main core (built, not tested)
- cpmode=16 (CP sleeps when idle): froze after ~46 s, same as before. apshare=60 (AP 60 %, CP ~55 % busy): the AP fell behind (18 % lost), fell back to one antenna, the CP stopped before the first frame: not a load problem. Both tests removed again.
- User: "revert to single antenna", then "take R1 and A2", "switch to 4bit to put less load on core", "do it".
- New (hook.c `mrc2`, `mrc2_frame`; viewer `mrc2v`): FOUR + OFDM30 with ant mask 0x0f and no second core: the ring's four antennas (8-bit I/Q, 8 B a sample) are weighted by the existing noise-weighted update (AP_MRC4_SKIP 0x05: R0 and A3 zero, R1 and A2 kept, ring indices 1 and 3; N3_OFDM_ANTS 0x0a for the meters) and summed by `ap_mrc4_combine_w_span` in tiles of 256 samples, then packed to 4+4 bits (saturating, shift = ap_mrc4_pick_shift + 6, header shift +6) at the native 30.72 MS/s, no resampling here (the viewer does it, as for one antenna: fmt 6, 16 KiB frames). Weights every 4th frame. Header fmt bits 4..5 = the antenna with the larger weight (HUD). Estimated 9 combine + ~6 pack + ~3 USB of the ~20 cycles a sample the core has.
- `N3_CP_MRC4 0`: the CP's four-antenna combining is compiled out on the N3 (hook 19024 of 24576 B). test.txt `cp=1` no longer gives the combination. Set it to 1 in hook.c to bring it back.
- Limits: 4-bit samples cap EVM at about -17 dB; the gain is in fades. A lighter two-antenna kernel (the loop still reads four antennas) would save ~4 cycles a sample.
- Evening, later: the two-antenna main-core build gave no whole frame (user: "not able to get whole frame"); reverted fully (hook, viewer, radio.c), back to the R0+R1 combine on the second core, 6-bit at 27 MS/s (hook 24236 B), test.txt cp=1. The single antenna path is 4-bit at 30.72 MS/s; hw27 (6-bit from the radio) stays off on the N3.
- 2026-12-20 night, weak-signal analysis of I:\OPENOFDM\open_ofdm.log (487 two-second lines): decoder stays locked down to EVM -10 dB (locked 1.00 above -10, 0.80 at -10..-8); pictures per 2 s fall from ~101 (EVM -16..-14) to 70 at -14..-12 and 29 at -10..-8. So the failure is picture decode, not lock: a lower lock threshold (item 2 as proposed) would not help. The decoder already has soft cell doubt (fe_doubts, hide). Per-antenna gain (item 7): the meter spread between antennas is ~20 dB in good stretches (19.7) as in weak ones (23), gain reached 35 dB in both: no sign that gain or spread is what limits weak stretches (strongest meter 4 dB lower there). Not built.
- 2026-12-20 night, single-antenna choice by decode quality (built, not tested): view.c keeps a decaying EVM per antenna (~30 reads), every 1 s the worst is doubted (counts 12 dB less in the hook's choice) if it is 3 dB worse than the best; let off after 30 s or at 1.5 dB. `radio_doubt()` (radio.c) puts the antenna into the flags of every request (the hook re-reads them at each one, hook.c ~1744): no restart, hook unchanged (24212 B). Only with cp=0 (30.72 MS/s single antenna). An in-hook SNR choice is not possible: single-antenna mode dumps only the selected antenna into the ring, and all four in a ring on the main core is the mrc2 attempt that lost frames.

#### 2026-12-21: CPU room
- The noise at 2 m (-39 dBm) is not the signal: gain 3 dB, EVM -14 to -18 dB. It comes from frames dropped with the queue full (`qdrop`), the resampler falling behind (`lag`) and samples lost at the radio's ring (`rlost`).
- `FE_Q_SLOTS` 16 -> 64; the decoder-load line; a timer on the equalizer's channel fits (`fit`, about 10 % of eq).
- Resampler placement, runs 07:39 (any core), 07:56 (cores 0+1) and 08:02 (core 0 alone): the numbers are in item 12. Back on any core.
- CPU-account build (`view/cpu_account.h`, thread names `oo_*`): built and packed, `tg dev check` passes, not yet tested.
- The DSP engine assessed for the N3: item 13.
