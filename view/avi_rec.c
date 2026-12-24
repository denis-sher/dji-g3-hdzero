/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The Goggles N3 only (TG_TUNE_LAYOUT 2): on the Goggles 3 this file is empty and nothing calls it. */
#include "../gen/tg_open_ofdm_contract.h"
#if TG_TUNE_LAYOUT == 2
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "avi_rec.h"
#include "avi_file.h"
#include "cells_rec.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef O_DIRECT
#define O_DIRECT 0
#endif

#define FOLDER    "/mnt/media_rw/sdcard0/OpenOFDM"
#define SLOTS     20u                   /* pictures that wait for the card: 0.66 s */
#define SLOT      (512u << 10)          /* one */
#define OUT       (1u << 20)            /* the encoder's output buffer: at 512 KB a busy 1080p picture overflowed it */
#define ION_CACHED 0x10u                /* duss_hal_mem_alloc: reading uncached memory cost 2 ms a picture */
#define CHUNK     (1u << 20)            /* written at a time */
#define STAGE     (2u << 20)
#define PART      3900000000ull         /* bytes a file: FAT32 ends at 4 GiB */
#define SYNC_US   2000000u
#define LOG_US    30000000u
#define FRAME     0x330                 /* the HAL's picture, as screen.c makes it */
#define STREAM    0x1c8                 /* and its stream of bytes: */
enum { ST_MEM = 0x20, ST_SIZE = 0x38, ST_OFF = 0x3c, ST_LEN = 0x40, ST_VALID = 0x1b8 };

static struct {
    int (*open)(const char *, void *, void **);
    int (*start)(void *, void *);
    int (*stop)(void *, void *);
    int (*close)(void *);
    int (*mem_alloc)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*mem_map)(void *, void **);
    int (*mem_sync)(void *, uint32_t, uint32_t, size_t);   /* (mem, direction, from, length) */
    int (*encfrm)(void *, void *);
} H;

typedef struct { uint32_t size, slot; int w, h; } rec_t;

static struct {
    int       want, busy, on;           /* atomic: shall run; a thread of it does; pictures are taken */
    int       any_disk;
    char      dir[200], wish[256];
    /* the picture's thread -> the encoder */
    sem_t     go;
    int       full;                     /* atomic: `frame` waits or is being encoded */
    int       packing;                  /* atomic: avi_rec_picture() is inside */
    screen_buf_t *held;
    uint8_t   frame[FRAME];
    uint32_t  slot;
    int       w, h;
    uint64_t  t0;
    uint32_t  next;                     /* the first slot not yet given: the picture's thread only */
    /* the encoder -> the writer */
    uint8_t  *ring;
    rec_t     rec[SLOTS];
    uint32_t  head, tail;               /* atomic */
    int       enc_done;                 /* atomic */
    int       failed;                   /* atomic: the encoder gave up */
    uint32_t  pictures, repeated, lost;
    uint64_t  bytes, enc_cpu, write_cpu;
    /* the encoder, kept from the first start on */
    void     *ienc, *out_mem;
    uint8_t  *out;
} R;

static uint64_t clock_us(clockid_t c) {
    struct timespec t;
    clock_gettime(c, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ---- the picture's thread ---- */
void avi_rec_picture(screen_buf_t *b, int w, int h) {
    if (!__atomic_load_n(&R.on, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&R.packing, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&R.on, __ATOMIC_SEQ_CST)) {
        const uint64_t now = clock_us(CLOCK_MONOTONIC), period = 1000000u / AVI_REC_FPS;
        if (!R.t0) R.t0 = now;
        const uint32_t slot = (uint32_t)((now - R.t0 + period / 4u) / period);
        if (slot >= R.next && w >= 96 && h >= 96 && !((w | h) & 1)) {
            if (__atomic_load_n(&R.full, __ATOMIC_ACQUIRE)) {
                __atomic_fetch_add(&R.lost, 1u, __ATOMIC_RELAXED);
            } else {
                memcpy(R.frame, screen_frame(b), FRAME);        /* as it is now: the screen may change size meanwhile */
                screen_hold(b);
                R.held = b; R.slot = slot; R.w = w; R.h = h;
                __atomic_store_n(&R.full, 1, __ATOMIC_RELEASE);
                sem_post(&R.go);
            }
            R.next = slot + 1u;
        }
    }
    __atomic_store_n(&R.packing, 0, __ATOMIC_RELEASE);
}

/* ---- the encoder ---- */
static void ordinary_thread(void) {
#if defined(__linux__)
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int c = 0; c < CPU_SETSIZE; c++) CPU_SET(c, &all);
    sched_setaffinity(0, sizeof all, &all);
    const struct sched_param sp = { 0 };
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    setpriority(PRIO_PROCESS, 0, 0);
#endif
}

/* The HAL has to know "/dev/ienc" already: screen.c registers it with its own devices */
static const char *encoder_open(void) {
    static uint32_t zero;
    if (R.ienc) return NULL;
    void *hal = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL), *vc = dlopen("libduml_vcodec.so", RTLD_NOW | RTLD_GLOBAL);
    if (!hal || !vc) return "no encoder library";
#define L(lib, f, n) if (!(*(void **)&H.f = dlsym(lib, n))) return "no " n;
    L(hal, open, "duss_hal_device_open")
    L(hal, start, "duss_hal_device_start")
    L(hal, stop, "duss_hal_device_stop")
    L(hal, close, "duss_hal_device_close")
    L(hal, mem_alloc, "duss_hal_mem_alloc")
    L(hal, mem_map, "duss_hal_mem_map")
    L(hal, mem_sync, "duss_hal_mem_sync_ext")
    L(vc, encfrm, "duss_hal_ienc_encfrm")
#undef L
    if (!R.out) {                       /* the output buffer: once, kept */
        void *ion = screen_ion(), *va = NULL;
        if (!ion || H.mem_alloc(ion, &R.out_mem, OUT, 0x80, 0, ION_CACHED) || H.mem_map(R.out_mem, &va) || !va) return "no buffer";
        R.out = va;
    }
    void *d = NULL;
    if (H.open("/dev/ienc", &zero, &d) || !d) return "the JPEG encoder does not open";
    R.ienc = d;
    return NULL;
}

static void encoder_close(void) {
    if (R.ienc) H.close(R.ienc);
    R.ienc = NULL;
}

static void *encoder_fn(void *arg) {
    (void)arg;
    ordinary_thread();
    const uint64_t c0 = clock_us(CLOCK_THREAD_CPUTIME_ID);
    uint8_t stream[STREAM];
    int started = 0, w = 0, h = 0, bad = 0;
    for (;;) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_nsec += 100000000;
        if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
        const int woke = sem_timedwait(&R.go, &t) == 0;
        if (!__atomic_load_n(&R.full, __ATOMIC_ACQUIRE)) {
            if (!woke && !__atomic_load_n(&R.on, __ATOMIC_SEQ_CST) && !__atomic_load_n(&R.packing, __ATOMIC_SEQ_CST)
                && !__atomic_load_n(&R.full, __ATOMIC_ACQUIRE)) break;
            continue;
        }
        uint32_t len = 0;
        int r = 0;
        if (__atomic_load_n(&R.on, __ATOMIC_SEQ_CST)) {
            if (R.w != w || R.h != h) {                         /* a new size: the encoder is set up again */
                if (started) H.stop(R.ienc, NULL);
                uint32_t stride;
                memcpy(&stride, R.frame + 0x40, 4);
                struct { uint32_t w, h, stride, slice, format, rc, bitrate, fps, mode, rsv; } cfg =
                    { (uint32_t)R.w, (uint32_t)R.h, stride, (uint32_t)R.h, 2, 1, AVI_REC_MBIT * 1000000u, AVI_REC_FPS, 1, 0 };
                r = H.start(R.ienc, &cfg);
                started = !r; w = started ? R.w : 0; h = started ? R.h : 0;
                fprintf(stderr, "open_ofdm: AVI recording: %dx%d (%d)\n", R.w, R.h, r);
            }
            if (!r) {
                memset(stream, 0, sizeof stream);
                memcpy(stream + ST_MEM, &R.out_mem, sizeof R.out_mem);
                const uint32_t size = OUT, one = 1;
                memcpy(stream + ST_SIZE, &size, 4);
                memcpy(stream + ST_VALID, &one, 4);
                struct { void *in, *out; uint32_t quality, rsv; } args = { R.frame, stream, 0, 0 };
                r = H.encfrm(R.ienc, &args);
                memcpy(&len, stream + ST_LEN, 4);
                if (!r && (len < 100 || len > OUT)) r = -1;
                if (!r) r = H.mem_sync(R.out_mem, 1, 0, (len + 63u) & ~63u);   /* drop what the CPU had cached of it */
                if (!r && (R.out[0] != 0xff || R.out[1] != 0xd8 || R.out[len - 2] != 0xff || R.out[len - 1] != 0xd9)) r = -1;
            }
        }
        screen_release(R.held);
        if (!r && len) {
            bad = 0;
            const uint32_t head = __atomic_load_n(&R.head, __ATOMIC_RELAXED);
            if (len > SLOT || head - __atomic_load_n(&R.tail, __ATOMIC_ACQUIRE) >= SLOTS) __atomic_fetch_add(&R.lost, 1u, __ATOMIC_RELAXED);
            else {
                memcpy(R.ring + (size_t)(head % SLOTS) * SLOT, R.out, len);
                R.rec[head % SLOTS] = (rec_t){ len, R.slot, w, h };
                __atomic_store_n(&R.head, head + 1u, __ATOMIC_RELEASE);
            }
        } else if (r) {
            if (bad++ == 0) fprintf(stderr, "open_ofdm: AVI recording: encoder: %d, %u bytes\n", r, len);
            __atomic_fetch_add(&R.lost, 1u, __ATOMIC_RELAXED);
            w = h = 0;
            if (bad >= 10) {
                __atomic_store_n(&R.failed, 1, __ATOMIC_RELEASE);
                __atomic_store_n(&R.on, 0, __ATOMIC_SEQ_CST);
            }
        }
        __atomic_store_n(&R.enc_cpu, clock_us(CLOCK_THREAD_CPUTIME_ID) - c0, __ATOMIC_RELAXED);
        __atomic_store_n(&R.full, 0, __ATOMIC_RELEASE);
    }
    if (started) H.stop(R.ienc, NULL);
    __atomic_store_n(&R.enc_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* ---- the writer ---- */
typedef struct {
    int      fd, number, part;
    uint8_t *stage, *head;              /* not yet written; the file's header pages */
    size_t   fill;
    uint64_t pos;                       /* stage[0]'s place in the file */
    uint32_t next;                      /* the next slot of the file's clock */
    avi_t    a;
} out_t;
static out_t O;

/* The staged whole pages to the card; all of it when everything is on a page's edge */
static int stage_write(void) {
    const size_t n = O.fill & ~(size_t)(AVI_PAGE - 1u);
    if (!n) return 0;
    if (lseek(O.fd, (off_t)O.pos, SEEK_SET) < 0 || cells_write_all(O.fd, O.stage, n) < 0) return -1;
    memmove(O.stage, O.stage + n, O.fill - n);
    O.fill -= n; O.pos += n;
    return 0;
}

/* The index piece, and with it everything before it is on the card and in the header */
static int piece(int sync) {
    O.fill += avi_close_piece(&O.a, O.stage + O.fill, O.pos + O.fill);
    if (stage_write() < 0) return -1;
    if (!sync) return 0;
    avi_head(&O.a, O.head);
    if (lseek(O.fd, 0, SEEK_SET) < 0 || cells_write_all(O.fd, O.head, AVI_HEAD) < 0) return -1;
    if (O.a.riff_at) {
        uint8_t *p = O.head + AVI_HEAD;
        avi_riff_page(&O.a, p);
        if (lseek(O.fd, (off_t)O.a.riff_at, SEEK_SET) < 0 || cells_write_all(O.fd, p, AVI_PAGE) < 0) return -1;
    }
    if (fsync(O.fd) < 0) return -1;
#if defined(__linux__)
    posix_fadvise(O.fd, 0, 0, POSIX_FADV_DONTNEED);
#endif
    return 0;
}

static int file_close(void) {
    int r = 0;
    if (O.fd < 0) return 0;
    r = piece(1);
    close(O.fd);
    O.fd = -1;
    return r;
}

static int file_open(int w, int h) {
    char name[300];
    if (O.part > 1) snprintf(name, sizeof name, "%s/OFDM_%04d_%d.avi", R.dir, O.number, O.part);
    else snprintf(name, sizeof name, "%s/OFDM_%04d.avi", R.dir, O.number);
    O.fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_DIRECT, 0644);
    if (O.fd < 0 && errno == EINVAL) O.fd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    fprintf(stderr, "open_ofdm: AVI recording: %s%s%s\n", name, O.fd < 0 ? ": " : "", O.fd < 0 ? strerror(errno) : "");
    if (O.fd < 0) return -1;
    avi_begin(&O.a, w, h, w * 2 > h * 3, 1000000000u / AVI_REC_FPS);
    avi_head(&O.a, O.head);
    O.fill = 0; O.pos = AVI_HEAD;
    return cells_write_all(O.fd, O.head, AVI_HEAD);
}

/* One chunk into the file, len 0: the picture before once more */
static int chunk_put(const uint8_t *p, uint32_t len) {
    if (O.a.entries == AVI_ENTRIES && piece(0) < 0) return -1;
    if (O.pos + O.fill - O.a.riff_at > AVI_RIFF) {
        if (piece(0) < 0) return -1;
        avi_next_riff(&O.a);
        avi_riff_page(&O.a, O.stage);
        O.fill = AVI_PAGE;
    }
    avi_picture(&O.a, O.stage + O.fill, O.pos + O.fill, len);
    O.fill += 8u;
    if (len) memcpy(O.stage + O.fill, p, len);
    O.fill += len;
    if (len & 1u) O.stage[O.fill++] = 0;
    return O.fill >= CHUNK ? stage_write() : 0;
}

/* The next waiting picture into the file; 0 none, 1 done, -1 the card */
static int take(void) {
    const uint32_t tail = R.tail;
    if (tail == __atomic_load_n(&R.head, __ATOMIC_ACQUIRE)) return 0;
    const rec_t r = R.rec[tail % SLOTS];
    if (O.fd >= 0 && (r.w != O.a.w || r.h != O.a.h || O.pos + O.fill > PART || O.a.pieces >= AVI_PIECES - 4u)) {
        if (file_close() < 0) return -1;
        O.part++;
    }
    if (O.fd < 0) {
        if (file_open(r.w, r.h) < 0) return -1;
    } else {
        for (uint32_t k = O.next; k < r.slot && k - O.next < 60u * AVI_REC_FPS; k++) {
            if (chunk_put(NULL, 0) < 0) return -1;
            __atomic_fetch_add(&R.repeated, 1u, __ATOMIC_RELAXED);
        }
    }
    O.next = r.slot + 1u;
    if (chunk_put(R.ring + (size_t)(tail % SLOTS) * SLOT, r.size) < 0) return -1;
    __atomic_fetch_add(&R.pictures, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&R.bytes, r.size, __ATOMIC_RELAXED);
    __atomic_store_n(&R.tail, tail + 1u, __ATOMIC_RELEASE);
    return 1;
}

static void report(const char *what, const char *why, uint64_t us) {
    const uint64_t cpu = __atomic_load_n(&R.enc_cpu, __ATOMIC_RELAXED) + R.write_cpu;
    fprintf(stderr, "open_ofdm: AVI recording %s%s%s: %u pictures, %u repeated, %u lost, %.0f MB in %.0f s, "
            "CPU %.1f%% of one core (encoding %.1f%%)\n", what, why ? ": " : "", why ? why : "", R.pictures, R.repeated, R.lost,
            (double)R.bytes * 1e-6, us * 1e-6, us ? 100.0 * (double)cpu / us : 0.0,
            us ? 100.0 * (double)__atomic_load_n(&R.enc_cpu, __ATOMIC_RELAXED) / us : 0.0);
}

static void *writer_fn(void *arg) {
    (void)arg;
    ordinary_thread();
    const uint64_t c0 = clock_us(CLOCK_THREAD_CPUTIME_ID);
    const char *why = NULL;
    pthread_t enc;
    int enc_runs = 0;
    memset(&O, 0, sizeof O);
    O.fd = -1; O.part = 1;
    R.pictures = R.repeated = R.lost = 0;
    R.bytes = R.enc_cpu = R.write_cpu = 0;
    R.head = R.tail = 0;
    R.t0 = 0; R.next = 0;
    R.full = R.enc_done = R.failed = 0;

    const int card = cells_card_wait(&R.want, R.any_disk, "AVI recording");
    if (card < 0) why = "stopped before the SD card was there";
    else if (!card) { why = "no SD card"; cells_rec_no_card_now(); }
    if (!why && mkdir(R.dir, 0755) < 0 && errno != EEXIST) why = strerror(errno);
    if (!why && !cells_room_left(R.dir)) why = "the card is full";
    if (!why && !R.ring) {
        uint8_t *m = mmap(NULL, (size_t)SLOTS * SLOT, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) why = "no memory";
        else R.ring = m;
    }
    if (!why) {
        void *s = NULL, *h = NULL;
        if (posix_memalign(&s, AVI_PAGE, STAGE) || posix_memalign(&h, AVI_PAGE, AVI_HEAD + AVI_PAGE)) why = "no memory";
        O.stage = s; O.head = h;
    }
    if (!why) why = encoder_open();
    if (!why) O.number = cells_next_number(R.dir);
    const uint64_t begun = clock_us(CLOCK_MONOTONIC);
    if (!why) {
        while (sem_trywait(&R.go) == 0) {}
        __atomic_store_n(&R.on, 1, __ATOMIC_SEQ_CST);
        if (pthread_create(&enc, NULL, encoder_fn, NULL)) why = "no thread";
        else enc_runs = 1;
    }
    uint64_t synced = begun, logged = begun;
    while (!why) {
        if (!__atomic_load_n(&R.want, __ATOMIC_ACQUIRE)) __atomic_store_n(&R.on, 0, __ATOMIC_SEQ_CST);
        const int done = __atomic_load_n(&R.enc_done, __ATOMIC_ACQUIRE);
        const int got = take();
        if (got < 0) { why = strerror(errno); break; }
        const uint64_t now = clock_us(CLOCK_MONOTONIC);
        if (O.fd >= 0 && now - synced >= SYNC_US) {
            if (piece(1) < 0) { why = strerror(errno); break; }
            synced = clock_us(CLOCK_MONOTONIC);
            if (!cells_room_left(R.dir)) why = "the card is full";
            R.write_cpu = clock_us(CLOCK_THREAD_CPUTIME_ID) - c0;
        }
        if (now - logged >= LOG_US) { report("runs", NULL, now - begun); logged = now; }
        if (!got) {
            if (done) break;
            usleep(20000);
        }
    }
    __atomic_store_n(&R.on, 0, __ATOMIC_SEQ_CST);
    if (enc_runs) pthread_join(enc, NULL);
    if (__atomic_load_n(&R.failed, __ATOMIC_ACQUIRE) && !why) why = "the JPEG encoder failed";
    if (file_close() < 0 && !why) why = strerror(errno);
    encoder_close();
    free(O.stage); free(O.head);
    R.write_cpu = clock_us(CLOCK_THREAD_CPUTIME_ID) - c0;
    if (why && R.wish[0]) unlink(R.wish);                      /* so nobody thinks it records */
    report("ended", why, clock_us(CLOCK_MONOTONIC) - begun);
    __atomic_store_n(&R.busy, 0, __ATOMIC_RELEASE);
    return NULL;
}

/* ---- */
int avi_rec_begin(const char *dir, int any_disk) {
    static int made;
    if (__atomic_load_n(&R.busy, __ATOMIC_ACQUIRE)) return -1;
    if (!made) { sem_init(&R.go, 0, 0); made = 1; }
    snprintf(R.dir, sizeof R.dir, "%s", dir ? dir : FOLDER);
    R.any_disk = any_disk;
    __atomic_store_n(&R.want, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&R.busy, 1, __ATOMIC_RELEASE);
    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);  /* a card can hang: nobody waits for this thread */
    const int r = pthread_create(&th, &a, writer_fn, NULL);
    pthread_attr_destroy(&a);
    if (r) __atomic_store_n(&R.busy, 0, __ATOMIC_RELEASE);
    return r ? -1 : 0;
}

void avi_rec_end(void) { __atomic_store_n(&R.want, 0, __ATOMIC_RELEASE); }

void avi_rec_poll(const char *wish, int on) {
    static int was;
    if (!on && !was) return;
    const int want = on && access(wish, F_OK) == 0;
    if (want == was) return;
    if (want) {
        snprintf(R.wish, sizeof R.wish, "%s", wish);
        if (avi_rec_begin(NULL, 0) < 0) return;                /* next time */
    } else {
        avi_rec_end();
        if (!on) unlink(wish);
    }
    was = want;
}

void avi_rec_stop(void) {
    avi_rec_end();
    for (int i = 0; i < 300 && __atomic_load_n(&R.busy, __ATOMIC_ACQUIRE); i++) usleep(10000);
}

void avi_rec_stats(avi_rec_stats_t *s) {
    s->pictures = __atomic_load_n(&R.pictures, __ATOMIC_RELAXED);
    s->repeated = __atomic_load_n(&R.repeated, __ATOMIC_RELAXED);
    s->lost = __atomic_load_n(&R.lost, __ATOMIC_RELAXED);
    s->bytes = __atomic_load_n(&R.bytes, __ATOMIC_RELAXED);
    s->cpu_us = __atomic_load_n(&R.enc_cpu, __ATOMIC_RELAXED) + R.write_cpu;
    s->on = __atomic_load_n(&R.on, __ATOMIC_RELAXED);
    s->busy = __atomic_load_n(&R.busy, __ATOMIC_ACQUIRE);
}
#endif /* TG_TUNE_LAYOUT == 2 */
