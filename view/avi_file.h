/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* An AVI of JPEG pictures that is whole at every sync: OpenDML with its index in pieces, so a battery that is pulled costs
 * what came after the last sync and nothing has to be repaired or converted.
 *
 *   0        RIFF 'AVI ' LIST hdrl (sizes, picture count, the index of the index pieces) JUNK, LIST movi
 *   AVI_HEAD pictures '00dc', an index piece 'ix00' and a JUNK up to a whole page at each sync, again and again
 *   then     from AVI_RIFF bytes on another RIFF 'AVIX', with a page of its own in front
 * All of it is written in whole pages and in order, but for the header pages, which are written again at a sync. */
#ifndef OFDM_AVI_FILE_H
#define OFDM_AVI_FILE_H
#include <stdint.h>
#include <string.h>

#define AVI_PAGE    4096u
#define AVI_HEAD    16384u
#define AVI_RIFF    (1000u << 20)       /* bytes of one RIFF: old players count them with 31 bits */
#define AVI_PIECES  960u                /* index pieces a file; one more: a new file */
#define AVI_ENTRIES 1024u               /* pictures an index piece */

typedef struct { uint64_t at; uint32_t size, pictures; } avi_piece_t;
typedef struct {
    int w, h, wide;                     /* wide: seen as 16:9, else 4:3 */
    uint32_t period_ns;
    uint32_t pictures, first_pictures;  /* in the file; in its first RIFF */
    uint32_t biggest;
    uint64_t riff_at, end;              /* the RIFF being written; the end of the file */
    uint64_t first_end;                 /* of the first RIFF once there is another, else 0 */
    avi_piece_t piece[AVI_PIECES];
    uint32_t pieces;
    uint32_t entry[AVI_ENTRIES][2];     /* the next index piece: from riff_at, bytes */
    uint32_t entries;
} avi_t;

static inline uint8_t *avi_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }
static inline uint8_t *avi_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); return p + 2; }
static inline uint8_t *avi_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); return p + 8; }
static inline uint8_t *avi_cc(uint8_t *p, const char *cc) { memcpy(p, cc, 4); return p + 4; }

static inline void avi_begin(avi_t *a, int w, int h, int wide, uint32_t period_ns) {
    memset(a, 0, sizeof *a);
    a->w = w; a->h = h; a->wide = wide; a->period_ns = period_ns;
    a->end = AVI_HEAD;
}

/* A picture's chunk header, 8 bytes; its bytes are at file place `at` + 8 */
static inline void avi_picture(avi_t *a, uint8_t *p, uint64_t at, uint32_t size) {
    avi_u32(avi_cc(p, "00dc"), size);
    a->entry[a->entries][0] = (uint32_t)(at + 8u - a->riff_at);
    a->entry[a->entries++][1] = size;
    a->pictures++;
    if (!a->riff_at) a->first_pictures++;
    if (size > a->biggest) a->biggest = size;
}

/* The index piece of the pictures since the last and the JUNK to a whole page, at file place `at`; at most
 * AVI_CLOSE_MAX bytes, returns how many */
#define AVI_CLOSE_MAX (32u + 8u * AVI_ENTRIES + 2u * AVI_PAGE)
static inline uint32_t avi_close_piece(avi_t *a, uint8_t *to, uint64_t at) {
    uint8_t *p = to;
    if (a->entries) {
        const uint32_t size = 24u + 8u * a->entries;
        p = avi_u32(avi_cc(p, "ix00"), size);
        p = avi_u16(p, 2); *p++ = 0; *p++ = 1;                 /* two words an entry, an index of chunks */
        p = avi_cc(avi_u32(p, a->entries), "00dc");
        p = avi_u32(avi_u64(p, a->riff_at), 0);
        memcpy(p, a->entry, 8u * a->entries);
        p += 8u * a->entries;
        a->piece[a->pieces++] = (avi_piece_t){ at, size + 8u, a->entries };
        a->entries = 0;
    }
    uint32_t left = (AVI_PAGE - (uint32_t)((at + (uint64_t)(p - to)) % AVI_PAGE)) % AVI_PAGE;
    if (left && left < 8u) left += AVI_PAGE;
    if (left) {
        p = avi_u32(avi_cc(p, "JUNK"), left - 8u);
        memset(p, 0, left - 8u);
        p += left - 8u;
    }
    a->end = at + (uint64_t)(p - to);
    return (uint32_t)(p - to);
}

/* The page in front of a further RIFF, at a->end (a whole page): now the RIFF being written */
static inline void avi_next_riff(avi_t *a) {
    if (!a->riff_at) a->first_end = a->end;
    a->riff_at = a->end;
    a->end += AVI_PAGE;
}
static inline void avi_riff_page(const avi_t *a, uint8_t to[AVI_PAGE]) {
    memset(to, 0, AVI_PAGE);
    const uint32_t n = (uint32_t)(a->end - a->riff_at);
    uint8_t *p = avi_cc(avi_u32(avi_cc(to, "RIFF"), n - 8u), "AVIX");
    p = avi_cc(avi_u32(avi_cc(p, "LIST"), n - 20u), "movi");
    avi_u32(avi_cc(p, "JUNK"), AVI_PAGE - 32u);
}

/* The file's first AVI_HEAD bytes as they are now */
static inline void avi_head(const avi_t *a, uint8_t to[AVI_HEAD]) {
    memset(to, 0, AVI_HEAD);
    const uint32_t riff = (uint32_t)(a->first_end ? a->first_end : a->end);
    uint32_t rate = 1000000000u, scale = a->period_ns ? a->period_ns : 16666667u;
    const uint32_t whole = (rate + scale / 2u) / scale;        /* 60.0008 pictures a second are 60 */
    const double fps = 1e9 / scale;
    if (fps - whole < 0.1 && whole - fps < 0.1) { rate = whole; scale = 1; }

    uint8_t *p = avi_cc(avi_u32(avi_cc(to, "RIFF"), riff - 8u), "AVI ");
    uint8_t *const hdrl = p;
    p = avi_cc(p + 8, "hdrl");
    p = avi_u32(avi_cc(p, "avih"), 56);
    p = avi_u32(p, (uint32_t)(1e6 / fps + 0.5));
    p = avi_u32(p, (uint32_t)(a->biggest * fps < 4e9 ? a->biggest * fps : 4e9));
    p = avi_u32(avi_u32(p, 0), 0x10u);                         /* it has an index */
    p = avi_u32(avi_u32(avi_u32(p, a->first_pictures), 0), 1);
    p = avi_u32(avi_u32(avi_u32(p, a->biggest + 8u), (uint32_t)a->w), (uint32_t)a->h) + 16;

    uint8_t *const strl = p;
    p = avi_cc(p + 8, "strl");
    p = avi_cc(avi_cc(avi_u32(avi_cc(p, "strh"), 56), "vids"), "MJPG") + 12;
    p = avi_u32(avi_u32(avi_u32(avi_u32(p, scale), rate), 0), a->pictures);
    p = avi_u32(avi_u32(avi_u32(p, a->biggest + 8u), 0xffffffffu), 0) + 4;
    p = avi_u16(avi_u16(p, (uint16_t)a->w), (uint16_t)a->h);
    p = avi_u32(avi_u32(avi_u32(avi_u32(avi_cc(p, "strf"), 40), 40), (uint32_t)a->w), (uint32_t)a->h);
    p = avi_cc(avi_u16(avi_u16(p, 1), 24), "MJPG");
    p = avi_u32(p, (uint32_t)(a->w * a->h * 3)) + 16;
    p = avi_u32(avi_cc(p, "indx"), 24u + 16u * AVI_PIECES);
    p = avi_u16(p, 4); *p++ = 0; *p++ = 0;                     /* four words an entry, an index of indexes */
    p = avi_cc(avi_u32(p, a->pieces), "00dc") + 12;
    uint8_t *e = p;
    for (uint32_t i = 0; i < a->pieces; i++) e = avi_u32(avi_u32(avi_u64(e, a->piece[i].at), a->piece[i].size), a->piece[i].pictures);
    p += 16u * AVI_PIECES;
    p = avi_u32(avi_cc(p, "vprp"), 68) + 8;                    /* the shape it is seen in: the pixels are not square */
    p = avi_u32(avi_u32(avi_u32(p, rate / scale), (uint32_t)a->w), (uint32_t)a->h);
    p = avi_u32(avi_u32(avi_u32(avi_u32(p, a->wide ? 16u << 16 | 9u : 4u << 16 | 3u), (uint32_t)a->w), (uint32_t)a->h), 1);
    p = avi_u32(avi_u32(avi_u32(avi_u32(p, (uint32_t)a->h), (uint32_t)a->w), (uint32_t)a->h), (uint32_t)a->w) + 16;
    avi_u32(avi_cc(strl, "LIST"), (uint32_t)(p - strl) - 8u);

    p = avi_cc(avi_u32(avi_cc(p, "LIST"), 16), "odml");
    p = avi_u32(avi_u32(avi_cc(p, "dmlh"), 4), a->pictures);
    avi_u32(avi_cc(hdrl, "LIST"), (uint32_t)(p - hdrl) - 8u);
    avi_u32(avi_cc(p, "JUNK"), AVI_HEAD - 12u - 8u - (uint32_t)(p - to));
    avi_cc(avi_u32(avi_cc(to + AVI_HEAD - 12u, "LIST"), riff - AVI_HEAD + 4u), "movi");
}
_Static_assert(16u * AVI_PIECES + 512u < AVI_HEAD, "avi head");
#endif
