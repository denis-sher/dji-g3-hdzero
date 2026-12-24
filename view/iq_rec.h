/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The IQ recorder: the radio's raw samples to the SD card, nothing decoded, nothing shown but the recorder's status.
 * For bench and range tests with the goggles lying beside the pilot, who flies on other goggles.
 *
 * Goggles 3, one antenna, the radio's own 27.000 MS/s, 8+8-bit I/Q (IQP_FMT_IQ88_27M): 54 MB/s. The file is the radio's
 * frames as they came (OFDM_DUMP's format, which `open_ofdm_view --replay` decodes): a 16-byte struct iqp_frame_hdr, then
 * its payload, frame after frame, nothing between. Each header has the frame's shift (an int8 value v stands for the
 * int16 sample (2v + 1) << (shift - 1)), its peak and the samples lost before it (to the radio's ring, its pauses, the
 * goggles' queues): sample k of a file is at k / 27e6 s, counting the lost ones. tools/iq2cs16.py makes demod-batch's
 * input of it.
 *
 * The receiver's loop hands every frame to iq_rec_put, which copies it into a RAM queue and never waits; a thread of its
 * own writes the queue to the card in large pieces (8 MiB, O_DIRECT where the file system takes it). A card that falls
 * behind for longer than the queue holds costs whole frames, which the next header's `lost` counts.
 *
 * Files in CARD/OpenOFDM: IQ_NNNN.iqp (IQ_NNNN_2.iqp ... after 3.9 GB each: the parts are one stream, `cat` joins them) and
 * IQ_NNNN.json: rate, format, frequency, antenna, gain, start time (UTC), every change of gain with its sample, and at
 * the end what was lost. */
#ifndef OFDM_IQ_REC_H
#define OFDM_IQ_REC_H
#include <stddef.h>
#include <stdint.h>

#define IQ_REC_RAM_MB    48u            /* the queue: 0.9 s of 54 MB/s (the goggles have some 90 MB free) */
#define IQ_REC_CHUNK     (8u << 20)     /* bytes a write */
#define IQ_REC_LOG_US    2000000u       /* the writer's line in the log */
#define IQ_REC_GAINS     4096           /* changes of gain the sidecar lists (more are counted only) */

typedef struct {
    const char *dir;                    /* NULL: the SD card's OpenOFDM folder */
    int any_disk;                       /* host tests: no SD card needed */
    uint32_t ram_mb;                    /* 0: IQ_REC_RAM_MB */
    uint32_t chunk;                     /* 0: IQ_REC_CHUNK (a multiple of 4096) */
    uint64_t part_bytes;                /* 0: 3.9 GB, rounded down to whole chunks */
    /* for the sidecar */
    uint32_t rate_hz;
    int freq_mhz, ant, gain_db, gain_auto, nco_500k;
    const char *ant_name, *engine;
} iq_rec_cfg_t;

enum { IQ_REC_OFF, IQ_REC_WAITING, IQ_REC_ON, IQ_REC_ENDING, IQ_REC_FAILED };

typedef struct {
    int state;                          /* IQ_REC_* */
    int number;                         /* NNNN of the files, 0 before they are open */
    uint64_t frames, samples;           /* queued (samples: those in the frames plus the lost ones, the file's length) */
    uint64_t dropped_frames, dropped_samples;   /* no room in the queue */
    uint64_t radio_lost;                /* samples the headers said were lost before they reached us */
    uint64_t written, queued_max;       /* bytes on the card; the queue's fullest */
    uint64_t ram;                       /* the queue's size */
    uint32_t write_max_us, gain_changes;
    char why[96];                       /* why it ended, "" when it was asked to */
} iq_rec_stats_t;

/* Starts the writer: it waits up to 5 s for the card, opens the files, then frames are taken. 0, or -1 one runs still */
int  iq_rec_begin(const iq_rec_cfg_t *cfg);
/* The receiver's thread: one frame (header + payload, len bytes) whose samples are at gain_db. Never waits. 1 queued,
 * 0 not taken (not recording yet or any more: not counted as lost), -1 dropped (the queue is full; the next one says so) */
int  iq_rec_put(const uint8_t *frame, size_t len, int gain_db);
void iq_rec_end(void);                  /* no more frames; the writer empties the queue and closes the files */
int  iq_rec_wait(int ms);               /* until the writer is done: 0, or -1 it still writes after ms */
void iq_rec_stats(iq_rec_stats_t *s);
#endif
