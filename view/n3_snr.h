/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Goggles N3: each antenna's HUD bars from its signal-to-noise ratio, which the radio measures while it receives
 * (ant4/hook/s2/s2_snr.h). Nothing to calibrate or store. */
#ifndef N3_SNR_H
#define N3_SNR_H

#define N3_NOISE_DBM (-95)          /* for the dBm figure, an estimate: thermal noise of 20 MHz and a usual noise figure */

static inline int n3_snr_bars(int snr_db)
{
    return snr_db >= 18 ? 4 : snr_db >= 12 ? 3 : snr_db >= 6 ? 2 : snr_db >= 1 ? 1 : 0;
}
#endif
