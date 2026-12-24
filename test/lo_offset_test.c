/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Where the receiver's own DC (the spur that spoils the carriers next to the DC hole at +45 dB) lands for an LO offset of
 * DSP 4 antennas: the view's CONFIGURE argument, our L1C's NCO step (ant4/hook/l1c_ofdm.c), the AP's DC bin from that
 * step (s2_auto_nco_read_hz, s2_dc_q8 in ant4/hook/ap_ofdm.c), the AP's DC exclusion (s2_demod_dc_near) and the CP's
 * comb fill (s2_cp_dc_comb), the distance to the nearest data carrier of the transmitter (OFDM_DATA_CELL), and the AP's
 * pilot-phase vote with the DC anywhere in the hole (vote_mask in s2_ofdm_demod.h, earlynerd's 71618ce: -79 kHz put it
 * on comb place K = -4). The default is -92 kHz now (view/settings.h OFDM_LO_OFFSET_4ANT).
 * cc -std=gnu11 -O2 -Wall -Wextra -Iview -o t test/lo_offset_test.c view/ofdm_tables.c -lm && ./t */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../ant4/hook/s2/s2_l1c_amt_lite.h"
#include "../ant4/hook/s2/s2_cp_mrc.h"
#include "../view/ofdm_tables.h"
#include "../view/settings.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

#define ADC_CLOCK_HZ 247000000u
/* ant4/hook/l1c_ofdm.c nco_step, as it is there */
static uint32_t nco_step(int32_t offset_hz) {
    uint32_t remainder = (uint32_t)(offset_hz < 0 ? -offset_hz : offset_hz);
    uint32_t step = 0u;
    for (unsigned bit = 0u; bit < 32u; bit++) {
        remainder <<= 1;
        step <<= 1;
        if (remainder >= ADC_CLOCK_HZ) { remainder -= ADC_CLOCK_HZ; step |= 1u; }
    }
    step += remainder >= ADC_CLOCK_HZ / 2u;
    return offset_hz < 0 ? 0u - step : step;
}
/* ant4/hook/s2/s2_auto_fe.h s2_auto_nco_read_hz (AMT Lite) */
static int32_t nco_read_hz(uint32_t step, uint32_t f_adc) { return (int32_t)(((int64_t)(int32_t)step * (int64_t)f_adc) >> 32); }
/* ant4/hook/ap_ofdm.c s2_dc_q8 at 27 MS/s */
static int32_t dc_q8(int32_t nco_hz) {
    if (nco_hz >  2000000) nco_hz =  2000000;
    if (nco_hz < -2000000) nco_hz = -2000000;
    return (nco_hz * 1024) / (int32_t)(27000000u / 256u);
}

/* the transmitter's data carriers: K = j - 513 (view/ofdm_frontend.c CARRIER) */
static int is_data(int k) {
    const int j = k + 513;
    if (j < 0 || j >= OFDM_N) return 0;
    for (int ph = 0; ph < 4; ph++) if (OFDM_DATA_CELL[ph][j]) return 1;
    return 0;
}
/* the nearest data carrier above and below carrier k_dc */
static void nearest(double k_dc, double *up, double *down) {
    int k = (int)ceil(k_dc);
    while (!is_data(k)) k++;
    *up = k - k_dc;
    k = (int)floor(k_dc);
    while (!is_data(k)) k--;
    *down = k_dc - k;
}

/* the receiver's DC as carrier, for the LO offset, a frequency error cfo_hz the DSP NCO takes off, integer shift sh */
static double dc_carrier(int lo_khz, int32_t cfo_hz, int sh, int32_t *q8_out, float *cp_bin_out) {
    const uint32_t arg = s2_amt_lite_cfg_arg(0x0fu, lo_khz);
    const int32_t off = s2_amt_lite_cfg_lo_off(arg);
    const uint32_t center = 5806000u, lo = (uint32_t)((int32_t)center + off);
    /* ant4/hook/l1c_ofdm.c (e4f47d2): within +-150 kHz the RXDFE NCO stays at 0 and the AP's DSP NCO takes the offset */
    const int32_t eff = (int32_t)lo - (int32_t)center;
    const uint32_t step = (eff >= -150 && eff <= 150) ? 0u : nco_step(eff * 1000);
    const int32_t hw_nco = nco_read_hz(step, ADC_CLOCK_HZ);
    const int32_t dsp_base = hw_nco - eff * 1000;              /* s2_auto_fe_init: dsp_nco_base_hz = hw_nco_hz - lo_off_hz */
    const int32_t nco_init = hw_nco - dsp_base;                /* nco_init_hz = hw_nco_hz - dsp_nco_base_hz */
    const int32_t fe_nco = nco_init - cfo_hz;                 /* s2_auto_fe.h: fe->nco_hz = fe->nco_init_hz - cfo_est */
    *q8_out = dc_q8(fe_nco);
    float f_dc = (float)fe_nco * (1024.0f / 27000000.0f);     /* cp_ofdm.c / ap_ofdm.c: k_dc = f_dc - 1 - sh */
    float k_dc = f_dc - 1.0f - (float)sh;
    *cp_bin_out = (fe_nco != 0) ? k_dc : 999.0f;
    return k_dc;
}

/* The AP's pilot-phase vote (s2_ofdm_demod_pre_mrc_gathered_n, 4 antennas, full gathers as s2_ofdm_demod_predict_gather
 * asks for them) on made-up symbols: carriers of size A, the 24 continual and the 28 scattered pilots of the symbol's
 * phase 4/3 A, comb place n = 55 (K = -4) never sent, and the receiver's DC at carrier k_dc, a tone of spur_a * A with
 * the leak of a tone between FFT bins, of another phase in every symbol. Returns the symbols whose phase came wrong,
 * of the last n_sym - 64. */
static uint32_t rnd_s = 1;
static float rnd_u(void) { rnd_s = rnd_s * 1664525u + 1013904223u; return (float)(rnd_s >> 8) * (1.0f / 16777216.0f); }
static double leak(double d) { return fabs(d) < 1e-9 ? 1.0 : sin(M_PI * d) / (M_PI * d); }
static int wrong_phases(double k_dc, double spur_a, int n_sym) {
    static struct s2_ofdm_demod d;
    static int16_t g[4][2 * S2_OFDM_GATHER_PRE_FULL_N];
    const int16_t *ptrs[S2_DEMOD_MAX_ANTS] = { g[0], g[1], g[2], g[3] };
    const double A = 2000.0, P = A * 4.0 / 3.0;
    s2_ofdm_demod_init(&d, 4);
    d.sh = 0;
    d.dc_skip = 1;
    d.dc_q8 = (int32_t)lround((k_dc + 1.0) * 256.0);       /* FFT bin of the DC * 256, as s2_dc_q8 gives it */
    int wrong = 0;
    for (int s = 0; s < n_sym; s++) {
        const int ph = (2 - s) & 3;                           /* the pilot phase goes down by one with each symbol */
        const double th = 2.0 * M_PI * rnd_u();
        int use_full; uint8_t pph;
        s2_ofdm_demod_predict_gather(&d, 0u, &use_full, &pph);
        for (int a = 0; a < 4; a++) {
            double re[S2_OFDM_GATHER_PRE_FULL_N] = { 0 }, im[S2_OFDM_GATHER_PRE_FULL_N] = { 0 };
            int ks[S2_OFDM_GATHER_PRE_FULL_N];
            for (int i = 0; i < 24; i++) { ks[i] = k_s2_ofdm_pilots[i]; re[i] = P * k_s2_ofdm_pilot_signs[i]; }
            for (int i = 0, k = -8; k <= 3; k++) if (k) ks[24 + i++] = k;
            for (int n = 0; n < 112; n++) {
                const int k = -444 + 8 * n, i = 35 + n;
                ks[i] = k;
                if (n == 55) continue;                          /* in the DC hole: never sent */
                if ((n & 3) == ph || k == -444 || k == 364 || k == 404 || k == 444) { re[i] = P * s2_cp_comb_sign(n); continue; }
                re[i] = (rnd_u() < 0.5f ? A : -A) * M_SQRT1_2;
                im[i] = (rnd_u() < 0.5f ? A : -A) * M_SQRT1_2;
            }
            ks[147] = 9999;
            for (int i = 0; i < (int)S2_OFDM_GATHER_PRE_FULL_N; i++) {
                if (ks[i] == 9999) continue;
                const double l = spur_a * A * leak(ks[i] - k_dc);
                re[i] += l * cos(th + a);
                im[i] += l * sin(th + a);
                g[a][2 * i]     = (int16_t)lround(re[i] > 32767 ? 32767 : re[i] < -32768 ? -32768 : re[i]);
                g[a][2 * i + 1] = (int16_t)lround(im[i] > 32767 ? 32767 : im[i] < -32768 ? -32768 : im[i]);
            }
        }
        float c, gg, bp; int good, need, slip; uint8_t out_ph; uint32_t idx;
        s2_ofdm_demod_pre_mrc_gathered_n(&d, ptrs, use_full, pph, 1, &c, &gg, &good, &out_ph, &bp, &need, &slip, &idx);
        if (s >= 64 && out_ph != ph) wrong++;
    }
    return wrong;
}

int main(void) {
    /* the argument: mask and offset come back as they went in, also below zero */
    const int offs[] = { 0, -105, 500, -500, 1, -1, 105 };
    for (size_t i = 0; i < sizeof offs / sizeof *offs; i++) {
        const uint32_t a = s2_amt_lite_cfg_arg(0x0fu, offs[i]);
        CHECK((a & 0xffffu) == 0x0fu && s2_amt_lite_cfg_lo_off(a) == offs[i]);
    }
    CHECK(s2_amt_lite_cfg_arg(0x0fu, 0) == 0x0fu);           /* offset 0: the argument as before */
    CHECK(s2_amt_lite_cfg_arg(0x03u, -105) == 0xff970003u);

    /* the NCO step brings the channel back to the middle: within 1 Hz */
    CHECK(abs(nco_read_hz(nco_step(-105000), ADC_CLOCK_HZ) + 105000) <= 1);
    CHECK(abs(nco_read_hz(nco_step(500000), ADC_CLOCK_HZ) - 500000) <= 1);
    CHECK(nco_step(0) == 0u);

    /* upstream's +500 kHz of before put the DC at carrier +18 (DEBUG_LOG of bb55fd9: "K = +19", in the data) */
    int32_t q8; float cpb;
    double k500 = dc_carrier(500, 0, 0, &q8, &cpb);
    CHECK(k500 > 17.5 && k500 < 18.5 && is_data(18));

    printf("LO offset -> receiver DC as carrier (sh 0), nearest data carrier above / below, over a frequency error of -13..+13 kHz\n");
    double worst0 = 1e9, worst105 = 1e9;
    for (int pass = 0; pass < 2; pass++) {
        const int lo = pass ? -105 : 0;
        double min_up = 1e9, min_down = 1e9, kmin = 1e9, kmax = -1e9;
        for (int32_t cfo = -13000; cfo <= 13000; cfo += 500) {
            const double k = dc_carrier(lo, cfo, 0, &q8, &cpb);
            double up, down;
            nearest(k, &up, &down);
            if (up < min_up) min_up = up;
            if (down < min_down) min_down = down;
            if (k < kmin) kmin = k;
            if (k > kmax) kmax = k;
            /* the AP takes the DC's own carriers out of the shift search and the noise: the carrier it is nearest */
            const int f = (int)lround(k + 1.0);               /* FFT bin: f = k + 1 + sh */
            int32_t dq = (int32_t)((((uint32_t)(f & 1023) << 8) - (uint32_t)q8) & 0x3ffffu);   /* s2_demod_dc_near */
            if (dq >= 0x20000) dq -= 0x40000;
            CHECK(dq > -384 && dq < 384);
            /* the CP fills no comb pilot of the data for it: none, or the one at -4 that is not sent anyway */
            const int n = s2_cp_dc_comb(cpb);
            CHECK(n == -1);
        }
        const double worst = min_up < min_down ? min_up : min_down;
        if (pass) worst105 = worst; else worst0 = worst;
        printf("  %+4d kHz: DC at carrier %+.2f..%+.2f, nearest data %.2f above, %.2f below, worst %.2f\n",
               lo, kmin, kmax, min_up, min_down, worst);
        CHECK(!is_data((int)floor(kmin)) && !is_data((int)ceil(kmax)));   /* in the hole */
    }
    /* about 4 carriers further from the data carrier above that it was nearest to, the worst side still further than before */
    CHECK(worst105 > worst0 + 1.0);
    double up0, down0, up1, down1;
    nearest(dc_carrier(0, 0, 0, &q8, &cpb), &up0, &down0);
    nearest(dc_carrier(-105, 0, 0, &q8, &cpb), &up1, &down1);
    CHECK(up1 - up0 > 3.9 && up1 - up0 < 4.1);

    /* with an integer shift of the transmitter's carriers the DC moves along: where it would land for sh -3..+3 */
    printf("integer shift sh: DC carrier at 0 kHz / %d kHz\n", -105);
    for (int sh = -3; sh <= 3; sh++) {
        const double a = dc_carrier(0, 0, sh, &q8, &cpb), b = dc_carrier(-105, 0, sh, &q8, &cpb);
        printf("  sh %+d: %+.2f%s / %+.2f%s\n", sh, a, is_data((int)lround(a)) ? " (data)" : "", b,
               is_data((int)lround(b)) ? " (data)" : "");
    }

    /* The pilot-phase vote with the receiver's DC as a tone 20 dB above a carrier (5.6 times would already outweigh the
     * pilots' boost on comb place n = 55). The bench of 2026-12-22 (VTX about 8 kHz off, nco -87 kHz at -79): at -79 kHz
     * the DC sat at carrier -4.3, on n = 55, and the phase turned again and again (ph=352/44 in 2 s); -105 kHz (-5.3) and
     * 0 (-1.3) stayed clean. Before the vote left n = 55 and the DC out, -4.3 and also -105 kHz with a VTX 13 kHz the
     * other way (-4.5) came wrong here. */
    printf("pilot-phase vote, the DC 20 dB above a carrier: symbols with a wrong phase of 1936\n");
    for (double k_dc = -8.0; k_dc <= 2.51; k_dc += 0.1) {
        const int w = wrong_phases(k_dc, 10.0, 2000);
        if (w || fabs(k_dc - lround(k_dc)) < 0.05 || fabs(k_dc + 4.3) < 0.05) printf("  DC at carrier %+.1f: %d\n", k_dc, w);
        CHECK(w == 0);
    }
    for (int lo = -150; lo <= 50; lo++) {                    /* every LO offset, the frequency error of the bench and +-13 kHz */
        for (int32_t cfo = -13000; cfo <= 13000; cfo += 1000) {
            const double k = dc_carrier(lo, cfo, 0, &q8, &cpb);
            if (lo % 5 && cfo % 13000) continue;               /* (the corners and every 5 kHz, to stay quick) */
            const int w = wrong_phases(k, 10.0, 600);
            if (w) printf("  LO %+d kHz, frequency error %+d Hz: DC at carrier %+.2f, %d wrong\n", lo, (int)cfo, k, w);
            CHECK(w == 0);
        }
    }
    CHECK(fabs(dc_carrier(-79, 8000, 0, &q8, &cpb) + 4.30) < 0.02);   /* the bench: nco -87 kHz at -79 */
    CHECK(fabs(dc_carrier(-105, 8000, 0, &q8, &cpb) + 5.29) < 0.02);
    CHECK(wrong_phases(-4.3, 0.0, 2000) == 0);                /* and without a spur */
    /* the default of e4f47d2: -92 kHz, the DC 3.5 carriers below the middle (carrier -4.49 here) */
    CHECK(OFDM_LO_OFFSET_4ANT == -92);
    CHECK(fabs(dc_carrier(OFDM_LO_OFFSET_4ANT, 0, 0, &q8, &cpb) + 4.49) < 0.02);
    for (int32_t cfo = -13000; cfo <= 13000; cfo += 1000)
        CHECK(wrong_phases(dc_carrier(OFDM_LO_OFFSET_4ANT, cfo, 0, &q8, &cpb), 10.0, 2000) == 0);

    printf(fails ? "%d FAILED\n" : "lo_offset: ok\n", fails);
    return fails != 0;
}
