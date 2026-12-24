/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The IQ recorder's queue and writer (iq_rec.h) */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "iq_rec.h"
#include "iq_pack.h"
#include "cells_rec.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#ifndef O_DIRECT
#define O_DIRECT 0
#endif

#define IQ_CARD     "/mnt/media_rw/sdcard0"
#define IQ_PART     3900000000ull       /* bytes a file: FAT32 ends at 4 GiB */
#define IQ_FREE_MIN (300ull << 20)      /* bytes left for DJI's recorder */
#define IQ_WHO      "IQ recording"

typedef struct { uint64_t sample, frame; int gain_db; } iq_gain_t;

static struct {
    iq_rec_cfg_t cfg;
    char dir[200], engine[48], ant_name[16];
    uint8_t *ring;
    uint64_t size, chunk, part;
    uint64_t head, tail;                /* bytes ever in (the receiver's thread) and out (the writer): atomic */
    int want, busy, taking, putting;    /* atomic: recording asked for; the writer runs; frames are taken; one is being put */
    int state;                          /* atomic, IQ_REC_* */
    int number, parts;
    /* the receiver's thread only, while taking */
    uint64_t pend_lost;
    int last_gain, have_gain;
    /* counters: written by one thread, read by any (atomic) */
    uint64_t frames, samples, dropped_frames, dropped_samples, radio_lost, written, queued_max;
    uint32_t write_max_us;
    /* the sidecar */
    pthread_mutex_t mu;
    iq_gain_t gains[IQ_REC_GAINS];
    uint32_t ngains, gain_changes;
    uint64_t start_unix_us;
    char start_utc[40], why[96];
} Q = { .mu = PTHREAD_MUTEX_INITIALIZER };

static int g_iq_hold;                   /* host tests: the writer stands still, as a card that stalls */

static uint64_t iq_clock_us(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ---- the receiver's thread ---- */
static void ring_put(uint64_t at, const uint8_t *src, size_t n) {
    const uint64_t off = at % Q.size, first = Q.size - off < n ? Q.size - off : n;
    memcpy(Q.ring + off, src, (size_t)first);
    if (first < n) memcpy(Q.ring, src + first, n - (size_t)first);
}

static int put(const uint8_t *frame, size_t len, int gain_db) {
    struct iqp_frame_hdr h;
    if (len < sizeof h || len > Q.size / 4u) return 0;
    memcpy(&h, frame, sizeof h);
    if (h.magic != IQP_MAGIC) return 0;
    const uint64_t head = __atomic_load_n(&Q.head, __ATOMIC_RELAXED);
    const uint64_t used = head - __atomic_load_n(&Q.tail, __ATOMIC_ACQUIRE);
    const uint64_t frames = __atomic_load_n(&Q.frames, __ATOMIC_RELAXED);
    if (used + len > Q.size) {
        /* (the first frame of a file has no time before it: nothing is carried into it) */
        if (frames) Q.pend_lost += (uint64_t)h.lost + h.n;
        __atomic_fetch_add(&Q.dropped_frames, 1u, __ATOMIC_RELAXED);
        __atomic_fetch_add(&Q.dropped_samples, (uint64_t)h.n, __ATOMIC_RELAXED);
        return -1;
    }
    uint64_t lost = 0u;
    if (frames) {
        lost = (uint64_t)h.lost + Q.pend_lost;
        __atomic_fetch_add(&Q.radio_lost, (uint64_t)h.lost, __ATOMIC_RELAXED);
    }
    Q.pend_lost = 0u;
    h.lost = lost > 0xffffffffull ? 0xffffffffu : (uint32_t)lost;
    const uint64_t at = __atomic_load_n(&Q.samples, __ATOMIC_RELAXED) + h.lost;
    if (!Q.have_gain || gain_db != Q.last_gain) {
        pthread_mutex_lock(&Q.mu);
        if (Q.ngains < IQ_REC_GAINS) Q.gains[Q.ngains++] = (iq_gain_t){ at, frames, gain_db };
        if (Q.have_gain) Q.gain_changes++;
        pthread_mutex_unlock(&Q.mu);
        if (Q.have_gain) fprintf(stderr, "open_ofdm: iq rec: gain %d -> %d dB from sample %llu (frame %llu)\n", Q.last_gain,
                                 gain_db, (unsigned long long)at, (unsigned long long)frames);
        Q.last_gain = gain_db;
        Q.have_gain = 1;
    }
    ring_put(head, (const uint8_t *)&h, sizeof h);
    ring_put(head + sizeof h, frame + sizeof h, len - sizeof h);
    __atomic_store_n(&Q.samples, at + h.n, __ATOMIC_RELAXED);
    __atomic_store_n(&Q.frames, frames + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&Q.head, head + len, __ATOMIC_RELEASE);
    if (used + len > Q.queued_max) __atomic_store_n(&Q.queued_max, used + len, __ATOMIC_RELAXED);
    return 1;
}

int iq_rec_put(const uint8_t *frame, size_t len, int gain_db) {
    if (!__atomic_load_n(&Q.taking, __ATOMIC_RELAXED)) return 0;
    __atomic_store_n(&Q.putting, 1, __ATOMIC_SEQ_CST);         /* first this, then "taking" again: see stop_taking() */
    const int r = __atomic_load_n(&Q.taking, __ATOMIC_SEQ_CST) ? put(frame, len, gain_db) : 0;
    __atomic_store_n(&Q.putting, 0, __ATOMIC_RELEASE);
    return r;
}

/* ---- the writer ---- */
static void stop_taking(void) {
    __atomic_store_n(&Q.taking, 0, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&Q.putting, __ATOMIC_SEQ_CST)) usleep(1000);
}

static int iq_room_left(const char *dir) {
    struct statvfs v;
    return statvfs(dir, &v) == 0 && (uint64_t)v.f_bavail * v.f_frsize > IQ_FREE_MIN;
}

static int iq_next_number(const char *dir) {
    int max = 0, k;
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) if (sscanf(e->d_name, "IQ_%d", &k) == 1 && k > max) max = k;
    if (d) closedir(d);
    return max + 1;
}

static void part_name(char *out, size_t n, int part) {
    if (part > 1) snprintf(out, n, "IQ_%04d_%d.iqp", Q.number, part);
    else snprintf(out, n, "IQ_%04d.iqp", Q.number);
}

static int open_part(int part) {
    char name[64], path[300];
    part_name(name, sizeof name, part);
    snprintf(path, sizeof path, "%s/%s", Q.dir, name);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_DIRECT, 0644);
    if (fd < 0 && errno == EINVAL) fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    fprintf(stderr, "open_ofdm: iq rec: %s%s%s\n", path, fd < 0 ? ": " : "", fd < 0 ? strerror(errno) : "");
    if (fd >= 0) Q.parts = part;
    return fd;
}

static void direct_off(int fd) {
#if O_DIRECT
    const int fl = fcntl(fd, F_GETFL);
    if (fl >= 0 && (fl & O_DIRECT)) (void)fcntl(fd, F_SETFL, fl & ~O_DIRECT);
#else
    (void)fd;
#endif
}

static int iq_write_all(int fd, const uint8_t *p, size_t n) {
    while (n) {
        const ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
#if O_DIRECT
        if (r < 0 && errno == EINVAL) {                        /* this file system cannot */
            const int fl = fcntl(fd, F_GETFL);
            if (fl >= 0 && (fl & O_DIRECT) && fcntl(fd, F_SETFL, fl & ~O_DIRECT) == 0) continue;
            errno = EINVAL;
        }
#endif
        if (r <= 0) { if (!r) errno = ENOSPC; return -1; }
        p += r; n -= (size_t)r;
    }
    return 0;
}

static const char *fmt_word(uint32_t fmt) {
    switch (fmt & IQP_FMT_MASK) {
    case IQP_FMT_IQ88_27M: return "IQ88_27M";
    case IQP_FMT_IQ66_27M: return "IQ66_27M";
    case IQP_FMT_IQ44_30M: return "IQ44_30M";
    case IQP_FMT_IQ44_20M: return "IQ44_20M";
    default: return "other";
    }
}

/* IQ_NNNN.json, written anew (through a .tmp) at the start and at the end */
static void sidecar(int done, uint32_t fmt, double secs) {
    char path[300], tmp[310];
    snprintf(path, sizeof path, "%s/IQ_%04d.json", Q.dir, Q.number);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { fprintf(stderr, "open_ofdm: iq rec: %s: %s\n", tmp, strerror(errno)); return; }
    const iq_rec_cfg_t *c = &Q.cfg;
    fprintf(f, "{\n  \"format\": \"openofdm-iqp-1\",\n");
    fprintf(f, "  \"layout\": \"radio frames back to back: 16-byte struct iqp_frame_hdr (view/iq_pack.h: magic u32 0x%08x, seq u16, "
               "fmt u8, shift u8, n u16, peak u16, lost u32; little-endian), then the payload; lost = samples missing before the frame\",\n",
            (unsigned)IQP_MAGIC);
    fprintf(f, "  \"sample_format\": \"%s\",\n", fmt_word(fmt));
    fprintf(f, "  \"sample_note\": \"IQ88_27M: int8 I, int8 Q a sample; v stands for int16 (2v+1) << (shift-1). IQ66_27M: 6+6 bits, "
               "two samples in 3 bytes. tools/iq2cs16.py converts\",\n");
    fprintf(f, "  \"rate_hz\": %u,\n  \"freq_mhz\": %d,\n", c->rate_hz, c->freq_mhz);
    fprintf(f, "  \"nco_500k\": %s,\n  \"center_note\": \"%s\",\n", c->nco_500k ? "true" : "false",
            c->nco_500k ? "the radio's +500 kHz NCO puts the channel at 0 Hz" : "the LO grid's offset is in the samples");
    fprintf(f, "  \"antenna\": %d,\n  \"antenna_name\": \"%s\",\n  \"engine\": \"%s\",\n", c->ant, Q.ant_name, Q.engine);
    fprintf(f, "  \"gain_mode\": \"%s\",\n  \"gain_db_start\": %d,\n", c->gain_auto ? "auto" : "fixed", c->gain_db);
    fprintf(f, "  \"start_utc\": \"%s\",\n  \"start_unix_us\": %llu,\n  \"clock_note\": \"the goggles' own clock\",\n",
            Q.start_utc, (unsigned long long)Q.start_unix_us);
    fprintf(f, "  \"parts\": [");
    for (int p = 1; p <= Q.parts; p++) {
        char name[64];
        part_name(name, sizeof name, p);
        fprintf(f, "%s\"%s\"", p > 1 ? ", " : "", name);
    }
    fprintf(f, "],\n  \"gain_changes\": [");
    pthread_mutex_lock(&Q.mu);
    for (uint32_t i = 0; i < Q.ngains; i++)
        fprintf(f, "%s\n    {\"sample\": %llu, \"frame\": %llu, \"gain_db\": %d}", i ? "," : "",
                (unsigned long long)Q.gains[i].sample, (unsigned long long)Q.gains[i].frame, Q.gains[i].gain_db);
    const uint32_t listed = Q.ngains, changes = Q.gain_changes;
    pthread_mutex_unlock(&Q.mu);
    fprintf(f, "%s],\n", listed ? "\n  " : "");
    fprintf(f, "  \"gain_changes_total\": %u,\n", changes);
    fprintf(f, "  \"complete\": %s,\n", done ? "true" : "false");
    fprintf(f, "  \"end\": {\"frames\": %llu, \"samples\": %llu, \"seconds\": %.3f, \"radio_lost_samples\": %llu, "
               "\"dropped_frames\": %llu, \"dropped_samples\": %llu, \"bytes\": %llu, \"wall_seconds\": %.3f, \"why\": \"%s\"}\n}\n",
            (unsigned long long)Q.frames, (unsigned long long)Q.samples, c->rate_hz ? (double)Q.samples / c->rate_hz : 0.0,
            (unsigned long long)Q.radio_lost, (unsigned long long)Q.dropped_frames, (unsigned long long)Q.dropped_samples,
            (unsigned long long)Q.written, secs, Q.why);
    const int bad = fflush(f) != 0 || fsync(fileno(f)) != 0;
    fclose(f);
    if (bad || rename(tmp, path) != 0) fprintf(stderr, "open_ofdm: iq rec: %s not written\n", path);
}

static uint8_t *ring_make(uint64_t want, uint64_t chunk, uint64_t *got) {
    for (uint64_t sz = want / chunk * chunk; sz >= 4u * chunk; sz = sz / 2u / chunk * chunk) {
        uint8_t *r = mmap(NULL, (size_t)sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (r == MAP_FAILED) continue;
        memset(r, 0, (size_t)sz);                              /* its pages are here before the receiver needs them */
        *got = sz;
        return r;
    }
    return NULL;
}

static void *writer_fn(void *arg) {
    (void)arg;
#if defined(__linux__)
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < CPU_SETSIZE; c++) CPU_SET(c, &all);
    sched_setaffinity(0, sizeof all, &all);                    /* the receiver's loop is bound to a core */
    const struct sched_param sp = { 0 };
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, -4);                          /* ahead of the goggles' background work, never of the radio */
#endif
    const char *why = NULL;
    char why_b[96] = "";
    int fd = -1, part = 1;
    uint64_t in_part = 0, synced = 0, t0 = 0, last_log = 0, log_written = 0, log_samples = 0;
    uint32_t fmt = IQP_FMT_IQ88_27M, fmt_known = 0;
    __atomic_store_n(&Q.state, IQ_REC_WAITING, __ATOMIC_RELEASE);
    const int card = cells_card_wait(&Q.want, Q.cfg.any_disk, IQ_WHO);
    if (card < 0) why = "stopped before the SD card was there";
    else if (!card) why = cells_card_on_usb() ? "no SD card (it is lent to a computer over USB)" : "no SD card";
    if (!why && mkdir(Q.dir, 0755) < 0 && errno != EEXIST) why = strerror(errno);
    if (!why && !iq_room_left(Q.dir)) why = "the card is full";
    if (!why && !Q.ring) {
        uint64_t got = 0;
        Q.ring = ring_make((uint64_t)(Q.cfg.ram_mb ? Q.cfg.ram_mb : IQ_REC_RAM_MB) << 20, Q.chunk, &got);
        Q.size = got;
        if (!Q.ring) why = "no memory for the queue";
        else fprintf(stderr, "open_ofdm: iq rec: queue %llu MB, writes of %llu MB\n", (unsigned long long)(got >> 20),
                     (unsigned long long)(Q.chunk >> 20));
    }
    if (!why) {
        Q.number = iq_next_number(Q.dir);
        if ((fd = open_part(part)) < 0) why = "no file";
    }
    if (!why) {
        Q.head = Q.tail = 0u;
        Q.pend_lost = 0u;
        Q.have_gain = 0;
        Q.start_unix_us = iq_clock_us(CLOCK_REALTIME);
        const time_t s = (time_t)(Q.start_unix_us / 1000000u);
        struct tm tm;
        gmtime_r(&s, &tm);
        char b[32];
        strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S", &tm);
        snprintf(Q.start_utc, sizeof Q.start_utc, "%s.%03uZ", b, (unsigned)(Q.start_unix_us / 1000u % 1000u));
        sidecar(0, fmt, 0.0);
        t0 = synced = last_log = iq_clock_us(CLOCK_MONOTONIC);
        __atomic_store_n(&Q.state, IQ_REC_ON, __ATOMIC_RELEASE);
        __atomic_store_n(&Q.taking, 1, __ATOMIC_RELEASE);
        fprintf(stderr, "open_ofdm: iq rec: IQ_%04d, %d MHz, antenna %s, %u S/s, gain %s %d dB, start %s\n", Q.number,
                Q.cfg.freq_mhz, Q.ant_name, Q.cfg.rate_hz, Q.cfg.gain_auto ? "auto from" : "fixed", Q.cfg.gain_db, Q.start_utc);
    }
    for (int last = 0; !why;) {
        if (!last && !__atomic_load_n(&Q.want, __ATOMIC_ACQUIRE)) {
            stop_taking();
            __atomic_store_n(&Q.state, IQ_REC_ENDING, __ATOMIC_RELEASE);
            last = 1;
        }
        const uint64_t head = __atomic_load_n(&Q.head, __ATOMIC_ACQUIRE), tail = Q.tail;
        if (!fmt_known && head - tail >= sizeof(struct iqp_frame_hdr)) {
            fmt = ((const struct iqp_frame_hdr *)(const void *)(Q.ring + tail % Q.size))->fmt & IQP_FMT_MASK;
            fmt_known = 1;
            fprintf(stderr, "open_ofdm: iq rec: the radio sends %s\n", fmt_word(fmt));
        }
        uint64_t n = head - tail;
        if (n > Q.chunk) n = Q.chunk;
        if (__atomic_load_n(&g_iq_hold, __ATOMIC_ACQUIRE) && !last) n = 0;
        if (n == Q.chunk || (last && n)) {
            if (in_part + n > Q.part) {
                const int bad = fsync(fd) < 0 ? errno : 0;
                close(fd);
                fd = -1;
                if (bad) { snprintf(why_b, sizeof why_b, "%s", strerror(bad)); why = why_b; break; }
                in_part = 0;
                if ((fd = open_part(++part)) < 0) { why = "no next file"; break; }
            }
            if (n < Q.chunk) direct_off(fd);                    /* the last piece: not a whole number of blocks */
            const uint64_t t = iq_clock_us(CLOCK_MONOTONIC);
            if (iq_write_all(fd, Q.ring + tail % Q.size, (size_t)n) < 0) {
                snprintf(why_b, sizeof why_b, "%s", strerror(errno));
                why = why_b;
                break;
            }
            const uint32_t took = (uint32_t)(iq_clock_us(CLOCK_MONOTONIC) - t);
            if (took > Q.write_max_us) __atomic_store_n(&Q.write_max_us, took, __ATOMIC_RELAXED);
            in_part += n;
            __atomic_fetch_add(&Q.written, n, __ATOMIC_RELAXED);
            __atomic_store_n(&Q.tail, tail + n, __ATOMIC_RELEASE);
        } else if (last) {
            break;
        } else {
            usleep(10000);                                     /* 8 MiB come in 155 ms at 54 MB/s */
        }
        const uint64_t now = iq_clock_us(CLOCK_MONOTONIC);
        if (now - synced >= IQ_REC_LOG_US) {                   /* the directory's entry gets the file's length only now */
            if (fsync(fd) < 0) { snprintf(why_b, sizeof why_b, "%s", strerror(errno)); why = why_b; break; }
            synced = iq_clock_us(CLOCK_MONOTONIC);
#if defined(__linux__)
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);      /* where O_DIRECT went through the cache: memory is short */
#endif
            if (!iq_room_left(Q.dir)) { why = "the card is full"; break; }
        }
        if (now - last_log >= IQ_REC_LOG_US) {
            const double dt = (now - last_log) * 1e-6;
            const uint64_t w = __atomic_load_n(&Q.written, __ATOMIC_RELAXED), sm = __atomic_load_n(&Q.samples, __ATOMIC_RELAXED);
            const uint64_t used = __atomic_load_n(&Q.head, __ATOMIC_ACQUIRE) - Q.tail;
            fprintf(stderr, "open_ofdm: iq rec: card %.1f MB/s, radio %.2f MS/s; %.2f GB, %.1f s in all; queue %llu of %llu MB "
                    "(fullest %llu); dropped %llu frames (%llu samples); radio lost %llu samples; longest write %.0f ms\n",
                    (w - log_written) * 1e-6 / dt, (sm - log_samples) * 1e-6 / dt, w * 1e-9,
                    Q.cfg.rate_hz ? (double)sm / Q.cfg.rate_hz : 0.0, (unsigned long long)(used >> 20),
                    (unsigned long long)(Q.size >> 20), (unsigned long long)(__atomic_load_n(&Q.queued_max, __ATOMIC_RELAXED) >> 20),
                    (unsigned long long)__atomic_load_n(&Q.dropped_frames, __ATOMIC_RELAXED),
                    (unsigned long long)__atomic_load_n(&Q.dropped_samples, __ATOMIC_RELAXED),
                    (unsigned long long)__atomic_load_n(&Q.radio_lost, __ATOMIC_RELAXED), Q.write_max_us * 1e-3);
            last_log = now;
            log_written = w;
            log_samples = sm;
        }
    }
    stop_taking();
    if (fd >= 0) {
        if (fsync(fd) < 0 && !why) { snprintf(why_b, sizeof why_b, "%s", strerror(errno)); why = why_b; }
        close(fd);
    }
    snprintf(Q.why, sizeof Q.why, "%s", why ? why : "");
    const double secs = t0 ? (iq_clock_us(CLOCK_MONOTONIC) - t0) * 1e-6 : 0.0;
    if (Q.number && Q.parts) sidecar(1, fmt, secs);
    fprintf(stderr, "open_ofdm: iq rec ended%s%s: IQ_%04d, %llu frames, %.1f s of samples, %.2f GB in %d file%s, %.1f s; "
            "dropped %llu frames (%llu samples), radio lost %llu samples, %u gain changes, longest write %.0f ms, queue fullest %llu MB\n",
            why ? ": " : "", why ? why : "", Q.number, (unsigned long long)Q.frames,
            Q.cfg.rate_hz ? (double)Q.samples / Q.cfg.rate_hz : 0.0, Q.written * 1e-9, Q.parts, Q.parts == 1 ? "" : "s", secs,
            (unsigned long long)Q.dropped_frames, (unsigned long long)Q.dropped_samples, (unsigned long long)Q.radio_lost,
            Q.gain_changes, Q.write_max_us * 1e-3, (unsigned long long)(Q.queued_max >> 20));
    __atomic_store_n(&Q.state, why ? IQ_REC_FAILED : IQ_REC_OFF, __ATOMIC_RELEASE);
    __atomic_store_n(&Q.busy, 0, __ATOMIC_RELEASE);
    return NULL;
}

/* ---- */
int iq_rec_begin(const iq_rec_cfg_t *cfg) {
    if (__atomic_load_n(&Q.busy, __ATOMIC_ACQUIRE)) return -1;     /* still writing the last one */
    Q.cfg = *cfg;
    snprintf(Q.dir, sizeof Q.dir, "%s", cfg->dir ? cfg->dir : IQ_CARD "/OpenOFDM");
    snprintf(Q.engine, sizeof Q.engine, "%s", cfg->engine ? cfg->engine : "E3T hook");
    snprintf(Q.ant_name, sizeof Q.ant_name, "%s", cfg->ant_name ? cfg->ant_name : "?");
    Q.cfg.dir = Q.dir; Q.cfg.engine = Q.engine; Q.cfg.ant_name = Q.ant_name;
    const uint64_t chunk = cfg->chunk && !(cfg->chunk & 4095u) ? cfg->chunk : IQ_REC_CHUNK;
    if (Q.ring && Q.chunk != chunk) { munmap(Q.ring, (size_t)Q.size); Q.ring = NULL; }
    Q.chunk = chunk;
    const uint64_t part = cfg->part_bytes ? cfg->part_bytes : IQ_PART;
    Q.part = part / chunk * chunk;
    if (Q.part < chunk) Q.part = chunk;
    if (Q.ring && cfg->ram_mb && ((uint64_t)cfg->ram_mb << 20) / chunk * chunk != Q.size) { munmap(Q.ring, (size_t)Q.size); Q.ring = NULL; }
    Q.number = Q.parts = 0;
    Q.frames = Q.samples = Q.dropped_frames = Q.dropped_samples = Q.radio_lost = Q.written = Q.queued_max = 0u;
    Q.write_max_us = 0u;
    Q.ngains = Q.gain_changes = 0u;
    Q.why[0] = 0;
    Q.start_utc[0] = 0;
    Q.taking = Q.putting = 0;
    __atomic_store_n(&Q.want, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&Q.busy, 1, __ATOMIC_RELEASE);
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);  /* a card can hang: nobody waits for this thread for ever */
    const int r = pthread_create(&th, &a, writer_fn, NULL);
    pthread_attr_destroy(&a);
    if (r) __atomic_store_n(&Q.busy, 0, __ATOMIC_RELEASE);
    return r ? -1 : 0;
}

void iq_rec_end(void) { __atomic_store_n(&Q.want, 0, __ATOMIC_RELEASE); }

int iq_rec_wait(int ms) {
    for (int i = 0; i < ms && __atomic_load_n(&Q.busy, __ATOMIC_ACQUIRE); i += 10) usleep(10000);
    return __atomic_load_n(&Q.busy, __ATOMIC_ACQUIRE) ? -1 : 0;
}

void iq_rec_stats(iq_rec_stats_t *s) {
    memset(s, 0, sizeof *s);
    s->state = __atomic_load_n(&Q.state, __ATOMIC_ACQUIRE);
    s->number = Q.number;
    s->frames = __atomic_load_n(&Q.frames, __ATOMIC_RELAXED);
    s->samples = __atomic_load_n(&Q.samples, __ATOMIC_RELAXED);
    s->dropped_frames = __atomic_load_n(&Q.dropped_frames, __ATOMIC_RELAXED);
    s->dropped_samples = __atomic_load_n(&Q.dropped_samples, __ATOMIC_RELAXED);
    s->radio_lost = __atomic_load_n(&Q.radio_lost, __ATOMIC_RELAXED);
    s->written = __atomic_load_n(&Q.written, __ATOMIC_RELAXED);
    s->queued_max = __atomic_load_n(&Q.queued_max, __ATOMIC_RELAXED);
    s->ram = Q.size;
    s->write_max_us = __atomic_load_n(&Q.write_max_us, __ATOMIC_RELAXED);
    pthread_mutex_lock(&Q.mu);
    s->gain_changes = Q.gain_changes;
    pthread_mutex_unlock(&Q.mu);
    if (s->state == IQ_REC_FAILED || s->state == IQ_REC_OFF) snprintf(s->why, sizeof s->why, "%s", Q.why);
}
