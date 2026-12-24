/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test of the IQ recorder (view/iq_rec.c, iq_pack.h's IQ88 packer): the hook's 8+8-bit pack against a plain
 * reference, and the queue and writer: frames on the card back to back as the radio sent them, parts that join up, a
 * stalled card that costs whole frames whose samples the next header's `lost` carries (so the file keeps its time),
 * the gain changes in the sidecar, and the end that writes what is left.
 *   cc -O1 -Wall -Wextra -D_GNU_SOURCE -Iview test/iq_rec_test.c view/cells_rec.c -lm -lpthread -o t && ./t */
#include "../view/iq_rec.c"
#include <stdlib.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* ---- the packer ---- */
static int sat8(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }

static void test_pack(void) {
    enum { N = 1001 };
    static uint32_t ring[2 * N];
    static uint8_t out[2 * N + 8];
    uint32_t seed = 12345u;
    int16_t I[N], Qv[N];
    for (int k = 0; k < N; k++) {
        seed = seed * 1103515245u + 12345u;
        I[k] = (int16_t)((int32_t)(seed >> 8) % 4096 - 2048);
        seed = seed * 1103515245u + 12345u;
        Qv[k] = (int16_t)((int32_t)(seed >> 8) % 4096 - 2048);
        if (k == 7) { I[k] = 32767; Qv[k] = -32768; }       /* saturates */
        ring[2 * k] = (uint16_t)I[k] | ((uint32_t)(uint16_t)Qv[k] << 16);
        ring[2 * k + 1] = 0xdeadbeefu;                       /* the other word of the record is not read */
    }
    for (uint32_t sh = 0; sh <= 9; sh++) {
        memset(out, 0x5a, sizeof out);
        const uint32_t pk = iqp_pack_iq88(ring, N, sh, out);
        const uint32_t s = sh > IQP_SHIFT_MAX_IQ88 ? IQP_SHIFT_MAX_IQ88 : sh;
        int bad = 0;
        uint32_t want_pk = 0;
        for (int k = 0; k < N; k++) {
            bad += (int8_t)out[2 * k] != sat8(I[k] >> s) || (int8_t)out[2 * k + 1] != sat8(Qv[k] >> s);
            if (k % 16 == 0) {
                const uint32_t a = (uint32_t)abs(I[k]), b = (uint32_t)abs(Qv[k]);
                want_pk = a > want_pk ? a : want_pk; want_pk = b > want_pk ? b : want_pk;
            }
        }
        CHECK(bad == 0);
        CHECK(out[2 * N] == 0x5a);                           /* nothing past the end */
        CHECK(pk == want_pk);
    }
    /* the payload's size and what the shift means: int16 (2v+1) << (s-1) is within a step of the sample */
    CHECK(iqp_payload_bytes(IQP_FMT_IQ88_27M, 15864u) == 31728u);
    CHECK(iqp_frame_bytes(IQP_FMT_IQ88_27M, 15864u) == 31744u);
    CHECK(IQP_F_IQ88 == IQP_F_IQ44 && !(IQP_F_IQ88 & (IQP_F_OFDM30 | IQP_F_OFDM27_HW | IQP_F_OFDM27_CP)));
}

/* ---- the recorder ---- */
#define FN 4000u                         /* samples a test frame: 8016 bytes */
static uint8_t g_frame[sizeof(struct iqp_frame_hdr) + 2u * FN];

static size_t make_frame(uint16_t seq, uint32_t lost, uint8_t shift) {
    struct iqp_frame_hdr h = { IQP_MAGIC, seq, IQP_FMT_IQ88_27M, shift, FN, 900u, lost };
    memcpy(g_frame, &h, sizeof h);
    for (uint32_t k = 0; k < 2u * FN; k++) g_frame[sizeof h + k] = (uint8_t)(seq * 7u + k);
    return sizeof g_frame;
}

static uint64_t wait_state(int want, int ms) {
    iq_rec_stats_t s;
    for (int i = 0; i < ms; i++) { iq_rec_stats(&s); if (s.state == want) return 1; usleep(1000); }
    return 0;
}

static uint8_t *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { *n = 0; return NULL; }
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)len + 1);
    *n = fread(b, 1, (size_t)len, f);
    b[*n] = 0;
    fclose(f);
    return b;
}

int main(void) {
    test_pack();

    char dir[256], path[400];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/iq_rec_XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    iq_rec_cfg_t cfg = { .dir = dir, .any_disk = 1, .ram_mb = 1, .chunk = 64u << 10, .part_bytes = 300u << 10,
                         .rate_hz = 27000000u, .freq_mhz = 5800, .ant = 2, .gain_db = 12, .gain_auto = 1, .nco_500k = 1,
                         .ant_name = "ring 2", .engine = "test" };

    /* not recording yet: not taken, not counted as lost */
    CHECK(iq_rec_put(g_frame, make_frame(0, 0, 4), 12) == 0);
    CHECK(iq_rec_begin(&cfg) == 0);
    CHECK(iq_rec_begin(&cfg) == -1);                         /* one at a time */
    CHECK(wait_state(IQ_REC_ON, 3000));

    /* 1: 60 frames, the first with a `lost` that has no time before it in the file; gain 12 -> 6 at frame 20 */
    uint64_t want_samples = 0;
    uint16_t seq = 0;
    for (int i = 0; i < 60; i++) {
        const uint32_t lost = i == 0 ? 777u : i == 30 ? 1000u : 0u;
        CHECK(iq_rec_put(g_frame, make_frame(seq++, lost, (uint8_t)(i < 40 ? 4 : 3)), i < 20 ? 12 : 6) == 1);
        want_samples += FN + (i ? lost : 0u);
        if (i % 8 == 7) usleep(2000);
    }
    /* 2: the card stalls: the 1 MiB queue fills, whole frames are dropped */
    __atomic_store_n(&g_iq_hold, 1, __ATOMIC_RELEASE);
    usleep(30000);
    int queued = 0, dropped = 0;
    uint64_t dropped_n = 0;
    for (int i = 0; i < 200; i++) {
        const uint32_t lost = i == 150 ? 50u : 0u;
        const int r = iq_rec_put(g_frame, make_frame(seq++, lost, 4), 6);
        if (r == 1) { queued++; want_samples += FN + lost; }
        else if (r == -1) { dropped++; dropped_n += FN + lost; }
    }
    CHECK(dropped > 0 && queued > 0);
    __atomic_store_n(&g_iq_hold, 0, __ATOMIC_RELEASE);
    usleep(50000);
    /* 3: after the stall: the first frame carries the dropped ones' samples */
    for (int i = 0; i < 10; i++) {
        CHECK(iq_rec_put(g_frame, make_frame(seq++, 0, 4), 9) == 1);
        want_samples += FN;
    }
    want_samples += dropped_n;
    iq_rec_end();
    CHECK(iq_rec_wait(5000) == 0);
    iq_rec_stats_t s;
    iq_rec_stats(&s);
    CHECK(s.state == IQ_REC_OFF && s.why[0] == 0);
    CHECK(s.number == 1);
    CHECK(s.frames == (uint64_t)(70 + queued));
    CHECK(s.dropped_frames == (uint64_t)dropped);
    CHECK(s.samples == want_samples);
    CHECK(s.gain_changes == 2);
    CHECK(iq_rec_put(g_frame, make_frame(seq, 0, 4), 9) == 0);  /* over */

    /* the parts, joined: the frames as queued, back to back, the time kept */
    uint8_t *all = NULL;
    size_t all_n = 0;
    int parts = 0;
    for (int p = 1; p < 100; p++) {
        if (p == 1) snprintf(path, sizeof path, "%s/IQ_0001.iqp", dir);
        else snprintf(path, sizeof path, "%s/IQ_0001_%d.iqp", dir, p);
        size_t n;
        uint8_t *b = slurp(path, &n);
        if (!b) break;
        CHECK(n <= (300u << 10) / (64u << 10) * (64u << 10));
        all = realloc(all, all_n + n);
        memcpy(all + all_n, b, n);
        all_n += n;
        free(b);
        parts++;
    }
    CHECK(parts >= 2);
    CHECK(all_n == s.written);
    CHECK(all_n == (size_t)s.frames * sizeof g_frame);
    uint64_t samples = 0, frames = 0;
    int ok = 1, after_stall = -1;
    for (size_t at = 0; at + sizeof(struct iqp_frame_hdr) <= all_n; at += sizeof g_frame, frames++) {
        struct iqp_frame_hdr h;
        memcpy(&h, all + at, sizeof h);
        ok &= h.magic == IQP_MAGIC && h.n == FN && (h.fmt & IQP_FMT_MASK) == IQP_FMT_IQ88_27M;
        ok &= all[at + sizeof h + 5] == (uint8_t)(h.seq * 7u + 5u);           /* its own payload */
        if (frames == 0) ok &= h.lost == 0;
        if (h.lost > 1000u && after_stall < 0) after_stall = (int)frames;
        samples += (uint64_t)h.lost + h.n;
    }
    CHECK(ok);
    CHECK(samples == s.samples);
    CHECK(after_stall == 70 - 10 + queued);                 /* the first one after the stall */

    /* the sidecar */
    snprintf(path, sizeof path, "%s/IQ_0001.json", dir);
    size_t jn;
    char *j = (char *)slurp(path, &jn);
    CHECK(j && strstr(j, "\"complete\": true"));
    CHECK(j && strstr(j, "\"sample_format\": \"IQ88_27M\""));
    CHECK(j && strstr(j, "\"rate_hz\": 27000000"));
    CHECK(j && strstr(j, "\"freq_mhz\": 5800"));
    CHECK(j && strstr(j, "{\"sample\": 0, \"frame\": 0, \"gain_db\": 12}"));
    char g2[96];
    snprintf(g2, sizeof g2, "{\"sample\": %u, \"frame\": 20, \"gain_db\": 6}", 20u * FN);
    CHECK(j && strstr(j, g2));
    CHECK(j && strstr(j, "\"gain_changes_total\": 2"));
    CHECK(j && strstr(j, "\"IQ_0001_2.iqp\""));
    snprintf(g2, sizeof g2, "\"dropped_frames\": %d", dropped);
    CHECK(j && strstr(j, g2));
    free(j);

    /* a second recording: the next number */
    CHECK(iq_rec_begin(&cfg) == 0);
    CHECK(wait_state(IQ_REC_ON, 3000));
    CHECK(iq_rec_put(g_frame, make_frame(1, 5, 4), 12) == 1);
    iq_rec_end();
    CHECK(iq_rec_wait(5000) == 0);
    iq_rec_stats(&s);
    CHECK(s.number == 2 && s.frames == 1 && s.written == sizeof g_frame);
    snprintf(path, sizeof path, "%s/IQ_0002.iqp", dir);
    size_t n2;
    uint8_t *b2 = slurp(path, &n2);
    CHECK(b2 && n2 == sizeof g_frame);                       /* the last piece, not a whole block */
    free(b2);
    free(all);

    /* keep the files for tools/test/test_iq2cs16.py when asked */
    if (!getenv("IQ_REC_KEEP")) {
        DIR *d = opendir(dir);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
            unlink(path);
        }
        if (d) closedir(d);
        rmdir(dir);
    } else printf("kept %s\n", dir);
    printf(fails ? "%d FAILED\n" : "iq_rec: ok\n", fails);
    return fails ? 1 : 0;
}
