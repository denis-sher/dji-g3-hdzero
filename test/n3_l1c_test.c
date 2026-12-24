/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Runs the four-antenna L1C's RF driver on the host against mocked registers.
 * Build and run both variants from the repository root:
 *   cc -O1 -std=gnu11 -Wall -DS2_BOARD_N3 -o t test/n3_l1c_test.c && ./t
 *   cc -O1 -std=gnu11 -Wall -o t test/n3_l1c_test.c && ./t
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../ant4u/hook/s2/s2_hw.h"
#include "../ant4u/hook/l1c/rfic_n3.h"

/* Replace the Cortex-M7 header and the register macros before the driver sees them. */
#define S2_CM7_H
static inline void cm7_nop(void) {}
static inline void cm7_dsb(void) {}
static inline void cm7_isb(void) {}
static inline void cm7_dmb(void) {}

#define SPI0 0x52008800u
#define SPI1 0x52009000u

static struct { uint32_t addr, val; } regs[512];
static unsigned n_regs;
static struct wr { uint8_t port, bank, reg, val; } wrs[4000];
static unsigned n_wrs;
static uint8_t bank_of[2];
static int tx_window_touched;

static uint32_t *slot(uint32_t addr)
{
    for (unsigned i = 0; i < n_regs; i++)
        if (regs[i].addr == addr) return &regs[i].val;
    regs[n_regs].addr = addr;
    return &regs[n_regs++].val;
}

static uint32_t *mock32(uint32_t addr)
{
    if (addr >= 0x52080000u && addr <= 0x5209ffffu) tx_window_touched = 1;
    if (addr == SPI0 + 0x44u || addr == SPI1 + 0x44u) {
        /* The status poll: the data register now holds the word just sent. */
        uint32_t port = addr == SPI1 + 0x44u;
        uint32_t w = *slot(addr - 0x44u + 0x14u);
        if (!(w & 0x8000u)) {
            struct wr e = { (uint8_t)port, bank_of[port], (uint8_t)(w >> 8), (uint8_t)w };
            if (n_wrs < sizeof(wrs) / sizeof(wrs[0])) wrs[n_wrs++] = e;
            if (e.reg == 0x7cu) bank_of[port] = e.val;
        }
        *slot(addr) = 0x6u;
    }
    return slot(addr);
}

#undef S2_REG32
#undef S2_REG8
#define S2_REG32(a) (*mock32((uint32_t)(a)))
#define S2_REG8(a)  ((uint8_t)0x31u) /* RC done, code 17 */

#include "../ant4u/hook/s2/s2_l1c_amt.h"
#include "../ant4u/hook/l1c/rxdfe.h"
#include "../ant4u/hook/l1c/rfic.c"

/* The receive lanes' driver, for the pin commands of its start; its DC functions are replaced below */
#define s2_amt_lite_rxdfe_set_dcoc_bypass real_set_dcoc_bypass
#define s2_amt_lite_rxdfe_measure_dc      real_measure_dc
#include "../ant4u/hook/l1c/rxdfe.c"
#undef s2_amt_lite_rxdfe_set_dcoc_bypass
#undef s2_amt_lite_rxdfe_measure_dc

void s2_amt_lite_rxdfe_set_dcoc_bypass(int b) { (void)b; }
int s2_amt_lite_rxdfe_measure_dc(uint32_t m, int32_t i[4], int32_t q[4])
{
    (void)m;
    memset(i, 0, 4 * sizeof(*i));
    memset(q, 0, 4 * sizeof(*q));
    return 1;
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

#ifdef S2_BOARD_N3
#define BOARD "N3"
#define PHYS(logical) ((logical) ^ 1u)
#else
#define BOARD "Goggles 3"
#define PHYS(logical) (logical)
#endif

static void reset(void)
{
    n_regs = n_wrs = 0;
    bank_of[0] = bank_of[1] = 0;
    g_rfic_awake[0] = g_rfic_awake[1] = 0;
    *slot(AFE_LOCK_REGISTER) = 1u;
}

/* The last value written to a register, or -1. */
static int last(uint32_t port, uint8_t bank, uint8_t reg)
{
    int v = -1;
    for (unsigned i = 0; i < n_wrs; i++)
        if (wrs[i].port == port && wrs[i].bank == bank && wrs[i].reg == reg) v = wrs[i].val;
    return v;
}

static void start(uint32_t mask, uint32_t mhz)
{
    struct s2_amt_lite_tune t;
    memset(&t, 0, sizeof(t));
    t.nf = 2284u + (mhz * 1000u - 5470000u) / 1000u;
    t.ant_mask = mask;
    t.gain_db = 20;
    CHECK(s2_amt_lite_rf_start(&t, NULL) == S2_AMT_LITE_OK, "start mask %x", (unsigned)mask);
}

static void check_no_tx(void)
{
    static const uint8_t tx_en[] = { 0x08u, 0x10u, 0x38u, 0x40u };
    for (unsigned i = 0; i < n_wrs; i++) {
        for (unsigned k = 0; k < 4; k++)
            CHECK(!(wrs[i].bank == 0 && wrs[i].reg == tx_en[k] && wrs[i].val != 0),
                  "TX enable reg %02x = %02x", wrs[i].reg, wrs[i].val);
        /* Banks 3 and 8 are the transmit side of the resonators. */
        CHECK(!((wrs[i].bank == 3 || wrs[i].bank == 8) && wrs[i].reg == 0x45u && wrs[i].val != 0),
              "bank %u reg 45 = %02x", wrs[i].bank, wrs[i].val);
    }
    CHECK(!tx_window_touched, "TXDFE address touched");
}

#ifdef S2_BOARD_N3
/* The DC diagnostic: leaves every probed register at 0x08, puts the gain back, transmits nothing. */
static void check_dc_diag(void)
{
    static uint32_t out[S2_N3_DC_DIAG_WORDS];
    reset();
    start(0x0f, 5746);
    n_wrs = 0;
    CHECK(s2_amt_lite_n3_dc_diag(0x0f, 20, out) == S2_AMT_LITE_OK, "DC diag");
    for (uint32_t port = 0; port < 2; port++)
        for (uint8_t bank = 5; bank <= 7; bank++)
            for (uint8_t reg = 0x4e; reg <= 0x51; reg++)
                CHECK(last(port, bank, reg) == 0x08, "port %u bank %u reg %02x left %02x",
                      (unsigned)port, bank, reg, (unsigned)last(port, bank, reg));
    check_no_tx();
}

#define AMPS 0x5200c814u
#define SW   0x5200c818u

static void check_seq(uint32_t mask, uint32_t c0, uint32_t c1, uint32_t c2)
{
    fire_rxdfe_sequencer(mask);
    const uint32_t *w[3] = { slot(MDM_SEQ0_RAM + 4u), slot(MDM_SEQ0_RAM + 8u), slot(MDM_SEQ0_RAM + 12u) };
    CHECK(*slot(MDM_SEQ0_RAM + 4u) == c0 && *slot(MDM_SEQ0_RAM + 8u) == c1 && *slot(MDM_SEQ0_RAM + 12u) == c2,
          "sequence %08x %08x %08x", (unsigned)*w[0], (unsigned)*w[1], (unsigned)*w[2]);
}

/* The external amplifiers: DJI's pins, when they change over, and the gain that makes up for it. */
static void check_lna(void)
{
    static const uint8_t on[4] = { 0x08, 0x40, 0x01, 0x02 }, byp[4] = { 0x18, 0xc0, 0x00, 0x00 };
    const uint32_t trims = 0xfbfafdfdu;         /* -3 -3 -6 -5 */
    s2_amt_lite_n3_lna_set(0, trims);

    reset();
    start(0x0f, 5880);
    CHECK(*slot(AMPS) == 0x4b && *slot(SW) == 0x02, "on: %02x %02x", (unsigned)*slot(AMPS), (unsigned)*slot(SW));
    check_seq(0x0f, 0x21000001u, 0x21030001u, 0x294b0001u);
    for (uint32_t a = 0; a < 4; a++) {
        reset();
        start(1u << a, 5880);
        CHECK(*slot(AMPS) == on[a] && *slot(SW) == 0x02, "antenna %u on: %02x", (unsigned)a, (unsigned)*slot(AMPS));
    }

    /* -1 bypasses, 9 turns on; between them nothing changes */
    reset();
    start(0x0f, 5880);
    s2_amt_lite_rf_set_gain(0x0f, 0, 0);
    CHECK(*slot(AMPS) == 0x4b, "0 dB: %02x", (unsigned)*slot(AMPS));
    s2_amt_lite_rf_set_gain(0x0f, -1, -1);
    CHECK(*slot(AMPS) == 0xd8 && *slot(SW) == 0x02, "-1 dB: %02x", (unsigned)*slot(AMPS));
    CHECK(s2_amt_lite_n3_lna_state() == (0xfu | 1u << 8 | 1u << 14 | 1u << 20 | 1u << 26), "state %08x",
          (unsigned)s2_amt_lite_n3_lna_state());
    for (uint32_t a = 0; a < 4; a++) {
        const uint8_t want = gain_db_to_rfic_idx(-1 + 18, (int8_t)(trims >> (8u * a)));
        CHECK(last(PHYS(a >> 1), 0, (a & 1u) ? 0x2d : 0x25) == want, "antenna %u bypassed gain", (unsigned)a);
    }
    s2_amt_lite_rf_set_gain(0x0f, 8, 8);
    CHECK(*slot(AMPS) == 0xd8, "8 dB: %02x", (unsigned)*slot(AMPS));
    s2_amt_lite_rf_set_gain(0x0f, 9, 9);
    CHECK(*slot(AMPS) == 0x4b, "9 dB: %02x", (unsigned)*slot(AMPS));
    for (uint32_t a = 0; a < 4; a++)
        CHECK(last(PHYS(a >> 1), 0, (a & 1u) ? 0x2d : 0x25) == gain_db_to_rfic_idx(9, 0), "antenna %u gain", (unsigned)a);

    /* Each antenna by itself, and one going off in the call that turns another on */
    for (uint32_t a = 0; a < 4; a++) {
        reset();
        start(0x0f, 5880);
        s2_amt_lite_rf_set_gain(1u << a, -5, -5);
        CHECK(*slot(AMPS) == ((0x4bu & ~(uint32_t)on[a]) | byp[a]), "only %u bypassed: %02x", (unsigned)a, (unsigned)*slot(AMPS));
    }
    reset();
    start(0x0f, 5880);
    s2_amt_lite_rf_set_gain(0x03, -5, 20);
    s2_amt_lite_rf_set_gain(0x03, 20, -5);
    CHECK(*slot(AMPS) == (0x08u | 0xc0u | 0x03u), "changed over: %02x", (unsigned)*slot(AMPS));
    check_seq(0x0f, 0x21000001u, 0x21030001u, 0x29cb0001u);
    start(0x0f, 5880);
    CHECK(s2_amt_lite_n3_lna_state() == 0u && *slot(AMPS) == 0x4b, "a new start forgets");

    /* 1: as before, at any gain; 2: only the switches as before */
    s2_amt_lite_n3_lna_set(1, trims);
    reset();
    start(0x0f, 5880);
    s2_amt_lite_rf_set_gain(0x0f, -10, -10);
    CHECK(*slot(AMPS) == 0xd8 && *slot(SW) == 0x03, "old: %02x %02x", (unsigned)*slot(AMPS), (unsigned)*slot(SW));
    CHECK(last(0, 0, 0x25) == gain_db_to_rfic_idx(-10, 0), "old gain");
    check_seq(0x0f, 0x21030001u, 0x21030001u, 0x29d80001u);
    s2_amt_lite_n3_lna_set(2, trims);
    reset();
    start(0x0f, 5880);
    CHECK(*slot(AMPS) == 0x4b && *slot(SW) == 0x03, "2: %02x %02x", (unsigned)*slot(AMPS), (unsigned)*slot(SW));
    s2_amt_lite_n3_lna_set(0, 0);
    check_no_tx();
}
#endif

int main(void)
{
    /* The N3 table against the values in the N3's own code. */
    static const struct { uint32_t mhz; uint16_t lna9, lna2, fe47; } known[] = {
        { 5633, 0x456a, 0x452a, 0x4724 }, { 5746, 0x4568, 0x4528, 0x4714 },
        { 5812, 0x4566, 0x4526, 0x4704 }, { 5880, 0x4565, 0x4525, 0x4704 },
    };
    for (unsigned i = 0; i < 4; i++) {
        struct rf_n3_words w = rf_n3_words(2284u + (known[i].mhz * 1000u - 5470000u) / 1000u);
        CHECK(w.b9_45 == known[i].lna9 && w.b2_45 == known[i].lna2, "%u LNA %04x/%04x",
              (unsigned)known[i].mhz, w.b9_45, w.b2_45);
        CHECK(w.b56_47 == known[i].fe47, "%u reg 47 %04x", (unsigned)known[i].mhz, w.b56_47);
    }
    CHECK(rf_n3_words(2447).b1_46 == 0x4688u, "5633 reg 46");
    CHECK(rf_n3_words(2626).b1_46 == 0x4685u, "5812 reg 46");

    /* Each antenna alone reaches one RF chip, the right one, on the right channel. */
    for (uint32_t ant = 0; ant < 4; ant++) {
        reset();
        start(1u << ant, 5746);
        uint32_t port = PHYS(ant >> 1);
        unsigned other = 0;
        for (unsigned i = 0; i < n_wrs; i++) other += wrs[i].port != port;
        CHECK(n_wrs > 0 && other == 0, "antenna %u: %u writes on the other chip", (unsigned)ant, other);
        CHECK((last(port, 0, 0x25) != 0x80) == !(ant & 1u), "antenna %u even gain", (unsigned)ant); /* 0x80: cold init */
        CHECK((last(port, 0, 0x2d) != 0x80) == (int)(ant & 1u), "antenna %u odd gain", (unsigned)ant);
        check_no_tx();
    }

    /* All four: cold-init and tune values. */
    reset();
    start(0x0fu, 5746);
    for (uint32_t p = 0; p < 2; p++) {
        CHECK(last(p, 0, 0x34) == 0x0b && last(p, 0, 0x1c) == 0x0b &&
              last(p, 0, 0x24) == 0x0b && last(p, 0, 0x2c) == 0x0b, "port %u channel enable", (unsigned)p);
        CHECK(last(p, 5, 0x44) == 0xfd, "port %u bank 5 reg 44 = %02x", (unsigned)p, last(p, 5, 0x44));
        CHECK(last(p, 7, 0x44) == 0xfd, "port %u bank 7 reg 44 = %02x", (unsigned)p, last(p, 7, 0x44));
#ifdef S2_BOARD_N3
        CHECK(last(p, 6, 0x41) == 0x02 && last(p, 5, 0x41) == 0x04, "port %u reg 41", (unsigned)p);
        CHECK(last(p, 9, 0x45) == 0x68 && last(p, 2, 0x45) == 0x28, "port %u LNA", (unsigned)p);
        CHECK(last(p, 5, 0x47) == 0x14 && last(p, 6, 0x47) == 0x14, "port %u reg 47", (unsigned)p);
#else
        CHECK(last(p, 6, 0x41) == 0x04 && last(p, 5, 0x41) == 0x04, "port %u reg 41", (unsigned)p);
        CHECK(last(p, 9, 0x45) == 0x65 && last(p, 2, 0x45) == 0x25, "port %u LNA", (unsigned)p);
        CHECK(last(p, 5, 0x47) == 0x04 && last(p, 6, 0x47) == 0x04, "port %u reg 47", (unsigned)p);
#endif
    }
    check_no_tx();

    /* Gain, RC and stop use the same chip as start. */
    reset();
    *slot(AFE_LOCK_REGISTER) = 1u;
    uint32_t rc = 0;
    CHECK(s2_amt_lite_measure_rc(0, &rc) == S2_AMT_LITE_OK && rc == 17, "RC");
    for (unsigned i = 0; i < n_wrs; i++) CHECK(wrs[i].port == PHYS(0u), "RC on the wrong chip");
    n_wrs = 0;
    s2_amt_lite_rf_set_gain(0x04u, 20, 20);
    CHECK(n_wrs && wrs[0].port == PHYS(1u), "gain chip");
    n_wrs = 0;
    s2_amt_lite_rf_stop(0x03u);
    CHECK(n_wrs && wrs[0].port == PHYS(0u), "stop chip");
    check_no_tx();

#ifdef S2_BOARD_N3
    check_dc_diag();
    check_lna();
#else
    CHECK(*slot(0x5200c814u) == 0u, "amplifiers off after the stop");
    reset();
    start(0x0fu, 5880);
    CHECK(*slot(0x5200c814u) == 0xd8u && *slot(0x5200c818u) == 0x03u, "Goggles 3 pins");
    fire_rxdfe_sequencer(0x0fu);
    CHECK(*slot(MDM_SEQ0_RAM + 4u) == 0x21030001u && *slot(MDM_SEQ0_RAM + 12u) == 0x29d80001u, "Goggles 3 sequence");
#endif
    printf("%s: %s\n", BOARD, fails ? "FAILED" : "ok");
    return fails != 0;
}
