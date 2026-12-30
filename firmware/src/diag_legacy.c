/* diag_legacy.c, Layer 3b: legacy diagnostic ops — from usb_backend_slcan.c
 * copied 1:1 (as of 0177e0dc); only sending goes through the
 * public usb_transport interface. */
#include "cancase/usb_transport.h"
#include "cancase/board_hal.h"
#include "cancase/candriver.h"
#include "cancase/diag_legacy.h"

/* IR is clear-on-read: legacy diagnostics also go through the single
 * centralized read/decode point in can_get_status(). */
static uint8_t diag_legacy_read_ir(void)
{
    can_status_t status;
    can_get_status(CAN_CH0, &status);
    return status.ir;
}

extern const char fw_ident[];
extern hal_status_t hal_init_step(unsigned step);

#define MT_WDT_CR     (*(volatile uint32_t *)0xFFFFFD40UL)  /* real WD  */
#define MT_PDSR       0xFFFFF03CUL
#define MT_PDR        0xFFFF0004UL
#define MT_PER        0xFFFF0000UL
#define MT_IDR        0xFFFF0014UL
#define MT_IFER       0xFFFF0034UL
#define MT_AIC_ICCR   0xFFFFF128UL
#define MT_AIC_IDCR   0xFFFFF120UL

static void mt_spin(uint32_t iters)
{
    volatile uint32_t n = iters;      /* verbatim fw/main.c spin() */
    while (n--) { }
}
#define mt_r16(a)  (*(volatile uint16_t *)(uintptr_t)(a))   /* lvalue, like REG16 */
#define mt_r32(a)  (*(volatile uint32_t *)(uintptr_t)(a))
#define MT_WDT_KICK()  (MT_WDT_CR = 0xA5000001u)

static void minimal_tx_6d(uint8_t *r, const uint8_t *cmd)
{
    volatile uint8_t *can = (volatile uint8_t *)(uintptr_t)SJA_BASE(0);
    const uint32_t flags = mt_r32((uint32_t)(uintptr_t)cmd + 12u);
    uint8_t st[400];
    uint32_t i;
    const uint16_t fstat = mt_r16(0x02000000UL + 0x30u);
    const uint16_t winfo = mt_r16(0x04000000UL + 0x104u);
    uint8_t mod;
    int rm = 0;

    for (i = 0; i < 400u; i++) st[i] = 0u;
    st[0] = (uint8_t)fstat; st[1] = (uint8_t)(fstat >> 8);
    st[2] = can[0x00];
    st[3] = (uint8_t)winfo; st[4] = (uint8_t)(winfo >> 8);

    /* v0.73: DETECT-LOOP (bit7) — original code from 0x2c7d8 onwards, verbatim */
    if (flags & 0x80u) {
        uint32_t it, ack_it = 0xFFFFu, stable = 0;
        uint8_t last_pb = 0xFFu;
        for (it = 0; it < 100u; it++) {
            uint16_t e0, e6, e0b;
            uint32_t pdsr;
            uint8_t pb;
            mt_r16(0x04000006UL) = 0x000Fu;                     /* e6      */
            e0 = mt_r16(0x04000000UL);                          /* e0      */
            e0 = (uint16_t)((e0 & 0x33Eu) | 0x400u);
            mt_r16(0x04000000UL) = e0;
            pdsr = mt_r32(MT_PDSR);
            pb = (pdsr & 0x1000u) ? 1u : 0u;
            mt_spin(9600u);                                     /* 2 ms    */
            e6 = mt_r16(0x04000006UL);
            e0b = mt_r16(0x04000000UL);
            if (it < 20u) {
                st[240 + it * 3u] = (uint8_t)e0b;
                st[241 + it * 3u] = (uint8_t)e6;
                st[242 + it * 3u] = pb;
            }
            if (pb == last_pb) stable++;
            else { stable = 0; last_pb = pb; }
            if (!(e0b & 0x400u) && ack_it == 0xFFFFu) ack_it = it;
            if (!(e0b & 0x400u) && stable >= 2u) break;
        }
        st[322] = (uint8_t)it; st[323] = (uint8_t)(it >> 8);
        st[324] = (uint8_t)mt_r16(0x04000000UL);
        st[325] = (uint8_t)(mt_r16(0x04000000UL) >> 8);
        st[326] = (ack_it == 0xFFFFu) ? 0xFFu : (uint8_t)ack_it;
        st[327] = last_pb;
        st[328] = (uint8_t)stable;
        st[296] = (uint8_t)mt_r16(0x04000000UL + 0x102u);   /* Phase C: was 0x040000102 (wrong) */
        st[297] = (uint8_t)(mt_r16(0x04000000UL + 0x102u) >> 8);
        st[298] = (uint8_t)mt_r16(0x04000000UL + 0x106u);
        st[299] = (uint8_t)(mt_r16(0x04000000UL + 0x106u) >> 8);
    }

    /* v0.66: doorbell arming (bit4) — verbatim */
    if (flags & 0x10u) {
        uint16_t vpig;
        st[220] = (uint8_t)mt_r16(0x04000004UL);
        st[221] = (uint8_t)(mt_r16(0x04000004UL) >> 8);
        st[222] = (uint8_t)mt_r16(0x04000000UL + 0x0Au);
        st[223] = (uint8_t)(mt_r16(0x04000000UL + 0x0Au) >> 8);
        st[224] = (uint8_t)mt_r16(0x04000000UL + 0x0Cu);
        st[225] = (uint8_t)(mt_r16(0x04000000UL + 0x0Cu) >> 8);
        st[226] = (uint8_t)mt_r16(0x04000000UL + 0x0Eu);
        st[227] = (uint8_t)(mt_r16(0x04000000UL + 0x0Eu) >> 8);
        st[228] = (uint8_t)mt_r16(0x04000000UL + 0x102u);
        st[229] = (uint8_t)(mt_r16(0x04000000UL + 0x102u) >> 8);
        vpig = (uint16_t)(st[226] | ((uint16_t)st[227] << 8));

        mt_r16(0x04000000UL) = (uint16_t)(mt_r16(0x04000000UL) | 0x100u);
        mt_spin(24000u);                            /* 5 ms  */
        mt_r16(0x04000000UL) = (uint16_t)(mt_r16(0x04000000UL) | 0x04u);
        mt_spin(48000u);                            /* 10 ms */

        {
            uint16_t cfg = mt_r16(0x04000000UL + 0x0Cu);
            cfg = (uint16_t)((cfg & ~1u) | 2u);
            mt_r16(0x04000000UL + 0x0Cu) = cfg;
            mt_r16(0x04000000UL) = (uint16_t)(mt_r16(0x04000000UL) | 0x100u);
            mt_spin(24000u);                        /* 5 ms  */
            mt_r16(0x04000000UL + 0x0Cu) = (uint16_t)(mt_r16(0x04000000UL + 0x0Cu) | 1u);
            st[232] = (uint8_t)mt_r16(0x04000000UL + 0x0Cu);
            st[233] = (uint8_t)(mt_r16(0x04000000UL + 0x0Cu) >> 8);
        }
        if (vpig & 0x10u) {                         /* variant path */
            uint16_t cfg = mt_r16(0x04000000UL + 0x0Cu);
            cfg = (uint16_t)((cfg & ~0x10u) | 0x20u);
            mt_r16(0x04000000UL + 0x0Cu) = cfg;
            mt_r16(0x04000000UL) = (uint16_t)(mt_r16(0x04000000UL) | 0x200u);
            mt_spin(24000u);                        /* 5 ms  */
            mt_r16(0x04000000UL) = (uint16_t)(mt_r16(0x04000000UL) | 0x08u);
            mt_spin(24000u);                        /* 5 ms  */
            mt_r16(0x04000000UL + 0x0Cu) = (uint16_t)(mt_r16(0x04000000UL + 0x0Cu) | 0x10u);
            st[238] = 1u;
        }
        st[230] = (uint8_t)mt_r16(0x04000000UL);
        st[231] = (uint8_t)(mt_r16(0x04000000UL) >> 8);
        st[234] = (uint8_t)mt_r16(0x04000000UL + 0x102u);
        st[235] = (uint8_t)(mt_r16(0x04000000UL + 0x102u) >> 8);
        mt_spin(96000u);                            /* 20 ms */
        st[236] = (uint8_t)mt_r16(0x04000000UL);
        st[237] = (uint8_t)(mt_r16(0x04000000UL) >> 8);

        /* v0.67: ch0 nibble -> 0x14 (0x2c184 mode-2 recipe) (bit5) */
        if (flags & 0x20u) {
            const uint16_t nb = mt_r16(0x04000000UL + 0x0Au);
            st[240] = (uint8_t)nb; st[241] = (uint8_t)(nb >> 8);
            mt_r16(0x04000000UL + 0x0Au) = 0x0014u;
            st[242] = (uint8_t)mt_r16(0x04000000UL + 0x0Au);
            st[243] = (uint8_t)(mt_r16(0x04000000UL + 0x0Au) >> 8);
            st[244] = (uint8_t)mt_r16(0x04000000UL);
            st[245] = (uint8_t)(mt_r16(0x04000000UL) >> 8);
            mt_spin(96000u);                        /* 50 ms Settle */
        }
        /* v0.67: PIO packet (plain) + AIC AFTER the nibble (0x2b460/0x2ccb4) */
        if (flags & 8u) {
            mt_r32(MT_PDR)    = 0x800u;
            mt_r32(MT_PER)    = 0xf3000000u;
            mt_r32(MT_IDR)    = 0xf3000000u;
            mt_r32(MT_IFER)   = 0xf3000000u;
            mt_r32(MT_AIC_ICCR) = 0x40000u;
            mt_r32(MT_AIC_IDCR) = 0x40000u;
        }
        mt_spin(14400u);                            /* 3 ms */

        /* WINDOW CHECK: write MOD=0x08, poll up to 500 ms */
        st[50] = can[0x00];
        {
            uint32_t k;
            for (k = 0; k < 50u; k++) {
                can[0x00] = 0x08u;
                mt_spin(4800u);                     /* 10 ms */
                if ((can[0x00] & 0x09u) == 0x08u) break;
            }
            st[51] = can[0x00];
            st[52] = (uint8_t)(k + 1u);
            st[53] = (k < 50u) ? 1u : 0u;
        }
        if (!st[53] && !(flags & 0x40u)) {
            /* window dead -> report without TX (v0.72: RX test continues) */
            for (i = 0; i < 400u; i++) r[16 + i] = st[i];
            return;
        }
    }

    /* v0.65b: isolation — ONLY when not in doorbell mode (Phase C: this was
     * completely absent from OpenFW; copied 1:1 from fw/main.c minimal_tx).
     * Flags: bit1 = isolation mode, bit2 = strobe on (Run B),
     * bit3 = PIO on (Run A). st: [40..41] FPGA version, [42..45] EBI_CSA,
     * [46] fpga-ok, [47] nibble-read, [49] strobe-pre, [50] MOD before
     * window check, [51] afterwards, [52] iterations, [53] window alive,
     * [54] Doorbell-Readback. */
    if (!(flags & 0x10u)) {
        const uint16_t fver = mt_r16(0x04000004UL);
        st[40] = (uint8_t)fver; st[41] = (uint8_t)(fver >> 8);
        st[46] = (fver != 0x0000u && fver != 0xFFFFu) ? 1u : 0u;
        if (!st[46]) {
            /* no FPGA mapped -> STOP, no arming (PoC-identical) */
            for (i = 0; i < 400u; i++) r[16 + i] = st[i];
            return;
        }
        {
            const uint32_t csa = mt_r32(0xFFE00000UL);
            st[42] = (uint8_t)csa; st[43] = (uint8_t)(csa >> 8);
            st[44] = (uint8_t)(csa >> 16); st[45] = (uint8_t)(csa >> 24);
        }
        st[47] = (uint8_t)mt_r16(0x04000000UL + 0x0Au);  /* read only, log */
        if (flags & 4u) {                                /* Run B: Strobe */
            st[49] = (uint8_t)mt_r16(0x04000000UL);
            mt_r16(0x04000000UL) = (uint16_t)(st[49] | 0x2000u);
            mt_spin(19200u);                             /* 20 ms */
            st[54] = (uint8_t)mt_r16(0x04000000UL);      /* doorbell acknowledgement */
        }
        if (flags & 8u) {                                /* Run A: PIO */
            /* PDR is set-only — PLAIN writes, no |= */
            mt_r32(MT_PDR)    = 0x800u;
            mt_r32(MT_PER)    = 0xf3000000u;
            mt_r32(MT_IDR)    = 0xf3000000u;
            mt_r32(MT_IFER)   = 0xf3000000u;
            mt_r32(MT_AIC_ICCR) = 0x40000u;
            mt_r32(MT_AIC_IDCR) = 0x40000u;
        }
        mt_spin(14400u);                                 /* 3 ms */
        /* WINDOW CHECK: write MOD=0x08, readback, poll up to 500 ms */
        st[50] = can[0x00];
        {
            uint32_t k;
            for (k = 0; k < 50u; k++) {
                can[0x00] = 0x08u;
                mt_spin(4800u);                          /* 10 ms */
                if ((can[0x00] & 0x09u) == 0x08u) break;
            }
            st[51] = can[0x00];
            st[52] = (uint8_t)(k + 1u);
            st[53] = (k < 50u) ? 1u : 0u;
        }
        if (!st[53] && !(flags & 0x40u)) {
            /* v0.72: RX test continues despite dead window (PoC-identical) */
            for (i = 0; i < 400u; i++) r[16 + i] = st[i];
            return;
        }
    }   /* end v0.65b isolation */

    /* 3a: reset mode on, poll bit0 until 1 (max 10 attempts, 0x2d708) */
    for (i = 0; i < 10u; i++) {
        can[0x00] = (uint8_t)(can[0x00] | 1u);
        mt_spin(30000u);                            /* 6.25 ms */
        if (can[0x00] & 1u) { rm = 1; break; }
    }
    st[5] = (uint8_t)rm;
    st[6] = can[0x00];

    /* 3b/3c/3d/3e: only if reset mode is set */
    if (rm) {
        can[0x1f] = (uint8_t)(can[0x1f] | 0x80u);   /* CDR: CBP/Peli? only |= */
        can[0x01] = 4u;                             /* CMR: abort            */
        can[0x01] = 8u;                             /* CMR: clear overrun    */
        can[0x01] = 2u;                             /* CMR: release RX buf   */
        can[0x04] = 0xa7u;                          /* IER                   */
        can[0x08] = 0xdbu;                          /* OCR                   */
        can[0x1f] = 0xc8u;                          /* CDR                   */
        can[0x10] = 0u; can[0x11] = 0u;             /* ACR 0..3              */
        can[0x12] = 0u; can[0x13] = 0u;
        can[0x14] = 0xffu; can[0x15] = 0xffu;       /* AMR 0..3              */
        can[0x16] = 0xffu; can[0x17] = 0xffu;
        if (!(flags & 0x10u))                       /* Arming (Run A/B)      */
            mt_r32(MT_PDR) = (flags & 8u) ? (0x200u | 0x800u) : 0x200u;
        can[0x06] = 0x00u;                          /* BTR0                  */
        can[0x07] = 0x1cu;                          /* BTR1: 500 kbit        */

        /* 3f: AFM on, reset mode off, poll bit0 until 0, mb6=4 strobe */
        can[0x00] = (uint8_t)(can[0x00] | 8u);
        can[0x00] = (uint8_t)(can[0x00] & ~1u);
        for (i = 0; i < 10u; i++) {
            mt_spin(30000u);
            if (!(can[0x00] & 1u)) break;
        }
        st[7] = can[0x00];
        mt_r16(0x04000000UL + 0x106u) = 4u;         /* Window-Strobe         */
        if (flags & 1u) {
            /* v0.61c: exact 0x18 chain (cand-bit-23 path): mb6=4 ->
             * Delay(750k) -> Transceiver-Enable G6 |= 0x30 (0x2c3a8,
             * ch0 bits 4/5) -> mb6=5 (0x2b660, channel active) */
            mt_spin(750000u);
            mt_r16(0x04000000UL + 0x06u) = (uint16_t)(mt_r16(0x04000000UL + 0x06u) | 0x30u);
            mt_r16(0x04000000UL + 0x106u) = 5u;
            st[10] = 1u;
        } else {
            for (i = 0; i < 10u; i++) {             /* Deadline-Wait */
                mt_spin(48000u);
                if ((i & 0x3FFFu) == 0u) MT_WDT_KICK();
                if (mt_r16(0x04000000UL + 0x106u) != 4u) break;  /* Ack */
            }
            st[8] = (uint8_t)mt_r16(0x04000000UL + 0x106u);
            st[9] = (i >= 10u) ? 1u : 0u;
        }
        /* v0.61c-2: 1-s observation window, MOD every ~10 ms */
        {
            uint8_t last = can[0x00];
            uint8_t nw = 0;
            st[11] = last;
            for (i = 0; i < 100u; i++) {
                mt_spin(48000u);
                if ((i & 0x3FFFu) == 0u) MT_WDT_KICK();
                mod = can[0x00];
                if (mod != last && nw < 12u) {
                    st[64 + nw * 2u] = (uint8_t)(i + 1u);
                    st[65 + nw * 2u] = mod;
                    nw++;
                    last = mod;
                }
            }
            st[12] = nw;
            st[13] = can[0x00];
        }
    }

    /* v0.71 I4: mb+6 = 5 after bus-on (bit7) */
    if (flags & 0x80u) {
        st[300] = (uint8_t)mt_r16(0x04000000UL + 0x102u);
        st[301] = (uint8_t)(mt_r16(0x04000000UL + 0x102u) >> 8);
        mt_r16(0x04000000UL + 0x106u) = 5u;
        st[302] = (uint8_t)mt_r16(0x04000000UL + 0x106u);
        st[303] = (uint8_t)(mt_r16(0x04000000UL + 0x106u) >> 8);
        st[304] = (uint8_t)mt_r16(0x04000000UL + 0x102u);
        st[305] = (uint8_t)(mt_r16(0x04000000UL + 0x102u) >> 8);
        mt_spin(960000u);                           /* 200 ms */
        st[306] = (uint8_t)mt_r16(0x04000000UL);
        st[307] = (uint8_t)(mt_r16(0x04000000UL) >> 8);
        st[308] = (uint8_t)mt_r16(0x04000000UL + 0x04u);
        st[309] = (uint8_t)(mt_r16(0x04000000UL + 0x04u) >> 8);
        st[310] = (uint8_t)mt_r16(0x04000000UL + 0x0Au);
        st[311] = (uint8_t)(mt_r16(0x04000000UL + 0x0Au) >> 8);
        st[312] = (uint8_t)mt_r16(0x04000000UL + 0x0Cu);
        st[313] = (uint8_t)(mt_r16(0x04000000UL + 0x0Cu) >> 8);
        st[320] = (uint8_t)mt_r16(0x04000000UL);
        st[321] = (uint8_t)(mt_r16(0x04000000UL) >> 8);
    }

    /* v0.68: RX TEST (bit6) — no TX; 5 s poll loop (50-ms intervals) */
    if (flags & 0x40u) {
        uint32_t polls = 0, rbs = 0, nf = 0, ndl = 0;
        uint8_t lsr = 0xFFu, lir = 0xFFu, lrxe = 0xFFu;
        for (i = 0; i < 100u; i++) {
            const uint8_t sr = can[0x02];
            const uint8_t ir = diag_legacy_read_ir();
            const uint8_t rxe = can[0x0e];
            polls++;
            if (sr != lsr || ir != lir || rxe != lrxe) {
                if (ndl < 15u) {
                    st[308 + ndl * 4u] = (uint8_t)i;
                    st[309 + ndl * 4u] = sr;
                    st[310 + ndl * 4u] = ir;
                    st[311 + ndl * 4u] = rxe;
                    ndl++;
                }
                lsr = sr; lir = ir; lrxe = rxe;
            }
            if (sr & 1u) {                          /* RBS: frame in FIFO */
                rbs++;
                if (nf < 4u) {
                    st[244 + nf * 16u] = can[0x10];
                    st[245 + nf * 16u] = can[0x11];
                    st[246 + nf * 16u] = can[0x12];
                    st[247 + nf * 16u] = can[0x13];
                    for (uint32_t j = 0; j < 8u; j++)
                        st[248 + nf * 16u + j] = can[0x14 + j];
                    nf++;
                }
                can[0x01] = 0x04u;                  /* CMR: RRB */
            }
            if ((i & 0x3FFFu) == 0u) MT_WDT_KICK();
            mt_spin(48000u);                        /* 50 ms */
        }
        st[240] = (uint8_t)polls; st[241] = (uint8_t)(polls >> 8);
        st[242] = (uint8_t)rbs;
        st[243] = (uint8_t)nf;
        st[368] = can[0x0e];
        st[369] = can[0x02];
        st[370] = diag_legacy_read_ir();
        for (i = 0; i < 400u; i++) r[16 + i] = st[i];
        return;
    }

    /* v0.65: ONE TX — PeliCAN TXB from 0x10, ID 0x321 (0x64/0x20) or
     * v0.71: ID 0x123 (0x24/0x60) + mg-Payload, DLC 8, CMR=0x01 */
    if (rm && !(can[0x00] & 1u)) {
        uint32_t w, nt = 0;
        can[0x10] = 0x00u;                          /* FF: standard frame */
        can[0x11] = (flags & 0x80u) ? 0x24u : 0x64u;
        can[0x12] = (flags & 0x80u) ? 0x60u : 0x20u;
        can[0x13] = 0x08u;                          /* DLC */
        {
            static const uint8_t mg[8] = {0xDE,0xAD,0xBE,0xEF,
                0xCA,0xFE,0xBA,0xBE};
            for (i = 0; i < 8u; i++)
                can[0x14 + i] = (flags & 0x80u) ? mg[i] : (uint8_t)i;
        }
        can[0x01] = 0x01u;                          /* CMR: TR */
        /* (a) TXERR pulse: ~1 ms intervals, 50 ms, log only non-zero */
        for (w = 0; w < 50u; w++) {
            mt_spin(4800u);
            if ((w & 0x3FFFu) == 0u) MT_WDT_KICK();
            mod = can[0x1c];
            if (mod != 0u && nt < 50u) {
                st[96 + nt * 2u] = (uint8_t)(w + 1u);
                st[97 + nt * 2u] = mod;
                nt++;
            }
        }
        st[96 + 100u] = (uint8_t)nt;
        /* (b) MOD poll: 10-ms intervals, 1 s — st[36..38], st[200..] */
        {
            uint8_t last = can[0x00];
            uint8_t nw = 0;
            st[36] = last;
            for (i = 0; i < 100u; i++) {
                mt_spin(48000u);
                if ((i & 0x3FFFu) == 0u) MT_WDT_KICK();
                mod = can[0x00];
                if (mod != last && nw < 12u) {
                    st[200 + nw * 2u] = (uint8_t)(i + 1u);
                    st[201 + nw * 2u] = mod;
                    nw++;
                    last = mod;
                }
                if (mod & 1u) break;                /* RM return: STOP */
            }
            st[37] = nw;
            st[38] = can[0x00];
        }
        /* (c) one-shot reads + ECC/RXERR/TXERR */
        st[24] = can[0x02];                         /* SR   */
        st[25] = diag_legacy_read_ir();              /* IR   */
        st[26] = can[0x1c];                         /* TXERR (RM-Alias) */
        st[27] = (uint8_t)mt_r16(0x04000000UL + 0x106u);  /* mb6 */
        st[60] = can[0x0c];                         /* ECC  */
        st[61] = can[0x0e];
        st[62] = can[0x0f];
        st[28] = can[0x1c];
        st[29] = can[0x1d];
        st[30] = 1u;                                /* TX sequence ran */
    }

    for (i = 0; i < 400u; i++)
        r[16 + i] = st[i];
}


int diag_legacy_op(uint16_t op, const uint8_t *cmd)
{
    /* slc_poll had st and pl2 in scope; reproduced locally here (1:1):
     * pl2 = payload length u32 @ cmd+4 (command layout ctx+0x24). */
    uint32_t pl2 = (uint32_t)cmd[4] | ((uint32_t)cmd[5] << 8) |
                   ((uint32_t)cmd[6] << 16) | ((uint32_t)cmd[7] << 24);
    hal_status_t st;
    if (op == 0x44u) {   /* 0x44, NOT 0x40: 0x40 = boot code download op, is
                                      * swallowed by the boot code (never reached the image) */
        /* v1.08c: reply MINIMAL ({step, err}) without SJA reads — the first
         * hardware contact showed: with the SJA reads in the reply, the
         * reply sending stalls for 20-30 s (live: H0 reply only after >8 s, the
         * next 0x33 returned the stale 0x40 bytes). The SJA reads
         * are now done by the 0x52 op — which has always taken <10 ms. */
        st = hal_init_step(cmd[8]);
        {
            uint8_t r2[18];
            r2[16] = cmd[8];
            r2[17] = (uint8_t)st;
            usb_transport_reply_hdr(r2, op, 0u, 2u);
            usb_transport_send(r2, 18u);
        }
        return 1;
    }
    if (op == 0x45u) {
        /* Diagnostics: read engine base region (0x0A/0x0C/0x0E + e4 + GCH02)
         * WITHOUT writes — discriminator: do the region READS cause a wedge? */
        uint8_t r5[16 + 12];
        {
            uint16_t v;
            v = mt_r16(0x04000004UL);  r5[16] = (uint8_t)v;  r5[17] = (uint8_t)(v >> 8);
            v = mt_r16(0x0400000AUL);  r5[18] = (uint8_t)v;  r5[19] = (uint8_t)(v >> 8);
            v = mt_r16(0x0400000CUL);  r5[20] = (uint8_t)v;  r5[21] = (uint8_t)(v >> 8);
            v = mt_r16(0x0400000EUL);  r5[22] = (uint8_t)v;  r5[23] = (uint8_t)(v >> 8);
            v = mt_r16(0x0400102UL);   r5[24] = (uint8_t)v;  r5[25] = (uint8_t)(v >> 8);
            v = mt_r16(0x0400106UL);   r5[26] = (uint8_t)v;  r5[27] = (uint8_t)(v >> 8);
        }
        usb_transport_reply_hdr(r5, op, 0u, 12u);
        usb_transport_send(r5, 16u + 12u);
        return 1;
    }
    if (op == 0x52u) {
        /* SJA ch0 live diagnostics: MOD, SR, IR, TXERR, RXERR (raw) */
        volatile uint8_t *can = (volatile uint8_t *)(uintptr_t)SJA_BASE(0);
        uint8_t r[16 + 5];
        r[16] = can[0x00];   /* MOD   */
        r[17] = can[0x02];   /* SR    */
        r[18] = diag_legacy_read_ir();   /* IR, centrally via can_get_status */
        r[19] = can[0x0F];   /* TXERR */
        r[20] = can[0x0E];   /* RXERR */
        usb_transport_reply_hdr(r, op, 0u, 5u);
        usb_transport_send(r, 21u);
        return 1;
    }
    if (op == 0x6Du ||                       /* direct                     */
        (op == 0x10u && pl2 == 0x6Du)) {     /* proven encoding: op 0x10,
                                              * memtype 0x6D (v068-v073 runner:
                                              * '<HHIII', flags in [12..15]) */
        uint8_t r6[16 + 400];
        minimal_tx_6d(r6, cmd);
        /* Phase C: PoC read_hdr echoes REG32(cmd+8) as addr — not 0. */
        usb_transport_reply_hdr(r6, 0x6Du,
                  (uint32_t)(uintptr_t)(*(volatile const uint32_t *)(const void *)(cmd + 8)),
                  400u);
        usb_transport_send(r6, 16u + 400u);
        return 1;
    }
    return 0;
}
