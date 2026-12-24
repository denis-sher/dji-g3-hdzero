# Goggles N3: debug access and what is on the goggles

For developers and agents working on the mod over USB. Observed on 2026-12-23 on one N3 (`zv300`,
`ro.product.device` = `e3t_zv300`, DJI build `10.00.59.41`) from a Windows 11 PC. Do not put serial numbers,
DJI files or dumps of the goggles into the repository.

## Connect

1. Plug in USB and wait until the goggles have booted.
2. Use a current adb (1.0.41 or newer, from the Android SDK `platform-tools`). An old one (1.0.32) early in
   `PATH` lists **no device at all**, without an error. Check `adb version` first.
3. `adb devices -l` should show `product:e3t_zv300`.
4. Only if ADB is not enabled yet: `./tg adb` in the tinkerglass checkout.

| Problem | What to do |
|---|---|
| `adb devices` is empty, the goggles show in Device Manager (`VID_2CA3`) | wrong adb (see 2); `adb kill-server`, then run the new one by full path |
| `./tg adb`: `LIBUSB_ERROR_ACCESS` | stop the adb server (`adb kill-server`), close web pages that use the goggles, replug |
| `adb.exe: more than one device/emulator` (comes and goes) | `adb -d shell ...` |
| Git Bash changes `/data/...` into a Windows path | `export MSYS_NO_PATHCONV=1` for adb calls; **unset it** for `./tg` (else node: `MODULE_NOT_FOUND`) |

Driver setup (WinUSB on *BULK Interface (Interface 4)*, Zadig): tinkerglass `docs/dev.md`.

## Build, deploy, debug: the whole round

The commands are for Git Bash. The layout they assume (of the PC above):

| What | Where |
|---|---|
| This mod | `<path to this repository>` |
| tinkerglass (commit `79b643f`) | `<path to tinkerglass>` |
| NDK | `<Android SDK>/ndk/28.2.13676358` |
| adb | `<Android SDK>/platform-tools/adb.exe` |

### 1. Build

```sh
cd /d/Projects/FPV/n3/tinkerglass-n3
ANDROID_NDK_HOME=<Android SDK>/ndk/28.2.13676358 ./tg dev pack \
    --dir=<path to this repository> --platform=zv300
git -C /d/Projects/FPV/n3/dji-goggles-3-dangy-ofdm_0.2.3 checkout -q -- gen/tg_open_ofdm_contract.h
```

- Result: `tinkerglass-n3/out/tinkerglass-mod-zv300.zip`. Copy the previous zip to another name first, to compare.
- The last line undoes the change the build makes to the generated header.
- The code-size budget warning is expected.
- `dev pack` does not rebuild `assets/`: see [BUILD-N3.md](BUILD-N3.md#build-the-zip).
- The mod is not under `tinkerglass-n3/mods/`, hence `--dir`.

### 2. Deploy

The way used: install the zip from the tinkerglass web app ([BUILD-N3.md](BUILD-N3.md#install-and-test)).

1. `adb kill-server` first. While the adb server runs, it holds the USB interface and the web app cannot connect.
2. In the web app (`./tg web`, or a hosted one) install the zip, **Developer mode** on.
3. To read logs over USB afterwards, close the web app's page, then use adb again.

`./tg dev push` and `./tg install --bundle=` have not been tried with this mod on the N3. Install only when the user
asks for it.

### 3. Test on the goggles

A run needs the user, and often the VTX. Before asking for one: check the zip holds the change, say which settings
to set, and make sure the log will show the answer.

- Card: `OPENOFDM/test.txt` holds the test keys ([BUILD-N3.md](BUILD-N3.md#tests-on-the-card-openofdmtesttxt)). With the card in
  the PC its drive letter varies. Eject it properly after writing.
- The card's copy of the log, `OPENOFDM/open_ofdm.log`, is written only while `test.txt` exists (may be empty). It
  is appended to: find the last session.

### 4. Logs

```sh
adb -d shell cat /data/tinkerglass/run/open_ofdm/open_ofdm.log
cd /d/Projects/FPV/n3/tinkerglass-n3 && ./tg logs --mod=open_ofdm --since=session
./tg status
```

### 5. Try a piece of code on the goggles without installing

For code that needs the hardware but no radio or screen, such as a recorder. A small `main()` plus stand-ins for what
it takes from other files (`view/avi_rec.c` needs `screen_ion`, `screen_frame`, `screen_hold`, `screen_release`).
`view/avi_rec.c` and its helpers in `view/cells_rec.c` and `view/screen.c` compile only with `TG_TUNE_LAYOUT 2`: use
`gen/tg_open_ofdm_contract.h` as the zv300 build of step 1 leaves it (the committed one is the Goggles 3's).

```sh
CC="/d/Android/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe --target=aarch64-linux-android28"
$CC -O2 -std=gnu11 -fPIE -pie -Iview -Igen main.c view/avi_rec.c view/cells_rec.c -o t -ldl      # no -lpthread

export PATH="/d/Android/android-sdk/platform-tools:$PATH" MSYS_NO_PATHCONV=1
D=/data/local/tmp/mytest
adb -d shell "mkdir -m 700 $D"
adb -d push t $D/t
adb -d shell "chmod 700 $D/t; cd $D && timeout 60 ./t"
adb -d shell "rm -rf $D; ls -A /data/local/tmp"      # always, and check that nothing of yours is left
```

- Run `adb push` with a relative local path: with `MSYS_NO_PATHCONV=1` a `/d/...` path is not translated.
- A script pushed and run with `sh` avoids quoting trouble for more than one command. Always set a `timeout`.
- The PC has no host C compiler. The C tests compile the same way and run on the goggles, e.g. `cells_test`:
  `$CC -O2 -D_GNU_SOURCE -Iview -Igen -fPIE -pie test/cells_test.c view/ofdm_blocks.c view/ofdm_tables.c
  view/ofdm_conceal.c -o t -lm`, run as `./t EMPTY_FOLDER` with `timeout 300`. It fails a few checks there with the
  recorder unchanged too: compare with a build of the last commit.

## What the USB shell may do

It is root (`u:r:su:s0`), but SELinux **stays enforcing** on the N3. tinkerglass never lifts it here (it
does on the Goggles 3), so there is no step that "unlocks" the shell.

| Works | Refused or empty |
|---|---|
| `getprop`, `mount`, `df`, `free` | `getenforce` (the refusal itself means enforcing) |
| `/data/tinkerglass/...` listing | `/proc/<pid>/...` of DJI's processes, `pidof`/`ps` show none of them |
| `/proc/devices`, `/sys/class/...`, CPU frequencies | `/proc/interrupts`, `/proc/iomem`, `/proc/modules` |
| `ls -lZ /dev/<name>` of a node you name | listing `/dev` |
| opening `/dev/ion`, `/dev/hx280`, `/dev/vc8000ej_pm` | `runcon u:r:dji_services:s0 ...` |
| `adb pull` of `/system/lib64/*.so` (keep outside the repository) | |

Mod code runs in `u:r:dji_services:s0` (the stock UI's domain), started by tinkerglass. See tinkerglass
`docs/architecture.md`, *Processes and SELinux domains*.

## Hardware

- 4 cores, 1.2 GHz. RAM 450 MB, about 85 MB free with buffers and cache counted as free; no swap.
- `/data`: 500 MB, about 450 MB free. `/vendor` is read-only. Never write `/system` or `/vendor` by hand.

## Files

| Path | What |
|---|---|
| `/data/tinkerglass/{config,current,log,run,state,tmp}` | tinkerglass |
| `/data/tinkerglass/run/open_ofdm/open_ofdm.log` | the mod's log |
| `/data/tinkerglass/run/open_ofdm/{status,panel,recorder,view.lock,camera_away}` | the mod's run files |
| `/data/local/tmp` | root only, label `system_data_file` |
| `/mnt/media_rw/sdcard0/OpenOFDM` | recordings on the card (was not there while no session ran) |

`./tg status` shows what is installed and whether a session runs; `./tg logs --mod=open_ofdm` the log.

## Video and JPEG encoder hardware

The mod uses the JPEG encoder for the AVI recording (`test.txt` `avi=1`, `view/avi_rec.c`). The table comes from file names, library
strings and device nodes. The H.264 and H.265 encoders have not been run.

| Item | Found |
|---|---|
| OMX components | `OMX.dji.video_encoder.avc.vc8000e`, `OMX.dji.video_encoder.hevc.vc8000e`, `OMX.dji.image_encoder.jpeg.vsi` |
| Libraries (`/system/lib64`) | `libOmxCore.so` (standard `OMX_Init`, `OMX_GetHandle`), `libOmxVC8000Enc.so`, `libOmxVsiJpegEncoder.so`, `libduml_vcodec.so`, `libvenc_util.so` |
| Device nodes (root, label `device`) | `/dev/hx280`, `/dev/codec-h264e`, `/dev/codec-h265e`, `/dev/codec-cdma`, `/dev/vc8000ej_pm`, `/dev/ion` |
| Names in the libraries but with no node seen | `/dev/ienc`, `/dev/venc0`, `/dev/venc3` |
| Configuration | `/system/etc/omx_config.json`, `/system/etc/codec_debug_conf.json` |
| Note from `libduml_vcodec.so` | the H.264 encoder takes NV12 only |

### Hardware JPEG through DUSS (what the mod does)

No OMX: `libduml_vcodec.so` exports `duss_hal_attach_verislcon_ienc`, `duss_hal_detach_verislcon_ienc` and
`duss_hal_ienc_encfrm`. Register the first two as `/dev/ienc` (a name in the HAL only, the node is `/dev/hx280`) in the
one `duss_hal_initialize` call, `device_open`, `device_start` with the size and bitrate, then `encfrm` with the
screen's own frame struct: nothing is copied. See `view/avi_rec.c` for the structs.

- Output buffer: allocate with flags `0x10` (cached), else reading a 144 KB JPEG costs 2 ms of CPU (uncached).
  Then `duss_hal_mem_sync_ext(mem, 1, 0, length)` after each picture, before the CPU reads it.
- 512 KB of output overflows at 1920x1080 (`JPEGENC_OUTPUT_BUFFER_OVERFLOW`); 1 MB was enough.

Measured 2026-12-23 with the recorder itself, from the USB shell, synthetic pictures, 30 fps, 30 Mbit/s set, writing to
`/data`: **2.7 % of one core** (1.9 % encoding) at 960x720 and at 1920x1080, about 130 KB a picture, all files read by
ffmpeg. 1080p lost 3 of 274 pictures. Not measured: writing to the SD card, beside the receiver and DJI's screen, and
from `u:r:dji_services:s0`.

### Hardware JPEG through OMX (slower, not used)

On 2026-12-23, by a throwaway test program from the USB shell, no mod session running. NV12 960x720 in,
MJPEG out, a synthetic picture with grain, 600 pictures paced at 60 fps:

| Bitrate set | Picture | Time per picture | The test process, of one core | Luma PSNR |
|---|---|---|---|---|
| none (0) | 12 KB | 2.8 ms | 7.6 % | 27 dB |
| 40 Mbit/s | 90 KB | 2.4 ms | 7.2 % | 34 dB |
| 80 Mbit/s | 180 KB | 2.8 to 3.3 ms | 7.7 %; 11.8 % with the picture copied in | 36 dB |

Not measured: CPU of the whole goggles, writing to the card, running beside the receiver and DJI's screen, and
running from `u:r:dji_services:s0`.

Where the CPU goes (80 Mbit/s, no copy, clocks fixed at 1.2 GHz): 7.2 % of one core, of which 6.5 % is the
component's own thread, about 1.1 ms per picture. It stayed the same with a 320x240 picture (7.6 % in all) and
with a smaller output buffer, so it is a fixed cost per picture. `simpleperf` is refused
(`perf_event_paranoid`).

How to call it:

- `dlopen("libduml_hal.so")` and `duss_hal_initialize` with `/dev/ion0` first, as `view/screen.c` does; without
  it `AllocateBuffer` returns `0x80001000`.
- Version word `0x00000001` in every OMX structure. Ports: 0 in (NV12, colour 21), 1 out (coding 8).
- Input stride is rounded up to 1024, and `nBufferSize` must hold a whole frame at that stride (1105920).
- The quality follows the **output** port's `nBitrate` and `xFramerate`. Left at 0 the pictures are very poor.
