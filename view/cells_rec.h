/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The lossless recorder: received pictures to the SD card as they came, without an encoder (cells_file.h).
 * The decoder's thread only packs a picture into a buffer, after the picture went to the display's thread; an ordinary
 * thread writes it. A card that is too slow costs pictures of the recording, never time of the live picture. */
#ifndef OFDM_CELLS_REC_H
#define OFDM_CELLS_REC_H
#include "ofdm_datalink.h"
#include "ofdm_mode.h"

#define CELLS_WISH "record.cells"       /* in the mod's run folder, made by record.c: recording is wanted. Taken away by the
                                         * recorder when it cannot (no card, card full): then nothing is being recorded */
/* the receiver's loop, a few times a second. wish: CELLS_WISH's path; on: the setting. Nothing is looked at while it is off */
void cells_rec_poll(const char *wish, int on);
/* the decoder's thread: a picture is complete. Never waits */
void cells_rec_picture(const uint8_t *cells, size_t n, const ofdm_mode_t *mode, const ofdm_osd_t *osd);
/* What the next pictures' records tell (cells_file.h cells_meta_t): OFDM_CONCEAL_* of the cells' doubts, OFDM_ENGINE_*, the
 * AP image; -2 / NULL: as it was */
void cells_rec_meta(int marks, int engine, const char *image);
void cells_rec_stop(void);              /* the end of the viewer; at most 3 s, whatever the card does */
/* where to, and the start without a wish: for tests and measurements */
int  cells_rec_begin(const char *dir, int any_disk);
void cells_rec_end(void);
/* A recording that was asked for ended because no SD card came within 5 s: 1 for CELLS_NO_CARD_US after (the HUD says
 * NO SD CARD then), until the next one begins. now_us: CLOCK_MONOTONIC */
#define CELLS_NO_CARD_US 10000000u
int  cells_rec_no_card(uint64_t now_us);
typedef struct { uint32_t pictures, lost, write_max_us; uint64_t bytes, pack_us, cpu_us; int on; } cells_rec_stats_t;
void cells_rec_stats(cells_rec_stats_t *s);
/* The SD card (/mnt/media_rw/sdcard0), waited for up to 5 s while *want is set: 1 there (or any_disk), 0 not, -1 *want
 * cleared meanwhile. who names the recorder in the log. Also the IQ recorder's (iq_rec.c) */
int  cells_card_wait(const int *want, int any_disk, const char *who);
int  cells_card_on_usb(void);           /* the card is lent to a computer over USB (a hint for the log) */
/* Also the AVI recorder's (avi_rec.c) */
void cells_rec_no_card_now(void);       /* a recording ended for want of a card (cells_rec_no_card) */
int  cells_room_left(const char *dir);
int  cells_next_number(const char *dir);   /* of the next OFDM_nnnn file there */
int  cells_write_all(int fd, const uint8_t *p, size_t n);
#endif
