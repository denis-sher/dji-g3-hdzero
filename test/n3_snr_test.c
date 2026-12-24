/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The N3's per-antenna signal-to-noise ratio (ant4/hook/s2/s2_snr.h) and its HUD bars (view/n3_snr.h).
 *   cc -O2 -std=gnu11 -Iview -Iant4/hook/s2 -o t test/n3_snr_test.c && ./t */
#include <stdio.h>
#include "n3_snr.h"
#include "s2_snr.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    CHECK(s2_snr_db(1.0f, 0.0f) == 0u && s2_snr_db(1.0f, -1.0f) == 0u, "no noise measured yet");
    CHECK(s2_snr_db(0.0f, 1e-4f) == 0u && s2_snr_db(1e-4f, 1e-4f) == 0u, "signal under the noise");
    float x = 1.0f;                                      /* a data carrier's SNR, 0 to 30 dB in 1 dB steps */
    for (int db = 0; db <= 30; db++, x *= 1.2589254f) {
        const int got = (int)s2_snr_db(x * 1e-5f / S2_SNR_PILOT_TO_DATA, 1e-5f);
        CHECK(got >= db - 1 && got <= db + 1, "%d dB reads %d", db, got);
    }
    CHECK(s2_snr_db(1.0f, 1e-9f) == 31u, "five bits");
    CHECK(n3_snr_bars(0) == 0 && n3_snr_bars(1) == 1 && n3_snr_bars(6) == 2 && n3_snr_bars(12) == 3 &&
          n3_snr_bars(18) == 4, "bars");
    printf("snr: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
