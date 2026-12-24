/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* One antenna's signal-to-noise ratio for the HUD, in whole dB from 0 to 31 (S2_AP_LEVEL).
 * sig: mean power of its continual pilots' references. noise: mean power of the empty carriers around DC. */
#ifndef S2_SNR_H
#define S2_SNR_H
#include <stdint.h>

#define S2_SNR_PILOT_TO_DATA 0.61f      /* a data carrier's power over a continual pilot's */

static inline uint32_t s2_snr_db(float sig, float noise)
{
    if (!(noise > 0.0f)) return 0u;
    union { float f; uint32_t u; } r = { sig * S2_SNR_PILOT_TO_DATA / noise };
    if (!(r.f > 1.0f)) return 0u;
    /* 10 log10(x) = 3.0103 log2(x); a float's bits are log2 to within 0.09 */
    const float db = 3.0103f * ((float)r.u * (1.0f / 8388608.0f) - 126.94f) + 0.5f;
    return db >= 31.0f ? 31u : (uint32_t)db;
}
#endif
