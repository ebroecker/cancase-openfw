/* Host-side unit tests for the pure candriver functions (no hardware). */
#include <stdio.h>
#include <assert.h>
#include "cancase/candriver.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

int main(void)
{
    /* FI encoding: FF<<7 | RTR<<6 | DLC */
    can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false };
    CHECK(can_fi_from_frame(&f) == 0x08);
    f.rtr = true;      CHECK(can_fi_from_frame(&f) == 0x48);
    f.rtr = false; f.extended = true; f.dlc = 2;
    CHECK(can_fi_from_frame(&f) == 0x82);

    /* std ID decode from RX window (oracle case: ID 0x100) */
    {   uint8_t win[3] = { 0x08, 0x20, 0x00 };   /* (0x2000)>>5 = 0x100 */
        uint32_t id;
        CHECK(can_decode_std_id(win, &id) == 0);
        CHECK(id == 0x100);
    }
    /* ext ID decode: 29-bit pattern 0x1ABCDEF -> (b1..b4)>>3 */
    {   uint32_t id29 = 0x1ABCDEF;
        uint32_t v = id29 << 3;
        uint8_t win[5] = { 0x88,
            (uint8_t)(v>>24), (uint8_t)(v>>16), (uint8_t)(v>>8), (uint8_t)v };
        uint32_t out;
        CHECK(can_decode_ext_id(win, &out) == 0);
        CHECK(out == id29);
    }
    /* DLC from FI */
    CHECK(can_dlc_from_fi(0x08) == 8);
    /* v1.08: FI DLC 9..15 (reserved) caps at 8 so data copies stay in-bounds */
    CHECK(can_dlc_from_fi(0x4F) == 8);
    CHECK(can_dlc_from_fi(0xF9) == 8);   /* reserved nibble 9 also capped */
    CHECK((can_fi_from_frame(&(can_frame_t){ .dlc = 15 }) & 0x0F) == 8);

    /* error model: corrected thresholds */
    CHECK(can_error_state_from(0)    == CAN_ERR_ACTIVE);
    CHECK(can_error_state_from(127)  == CAN_ERR_ACTIVE);   /* 127 alone is ambiguous; SR.BS decides */
    CHECK(can_error_state_from(128)  == CAN_ERR_PASSIVE);
    CHECK(can_error_state_from(255)  == CAN_ERR_PASSIVE);

    /* BTR table: 500k oracle-verified values must never drift */
    {   uint8_t b0, b1;
        CHECK(can_btr_for_bitrate(500000, &b0, &b1) == 0);
        CHECK(b0 == 0x00 && b1 == 0x1C);
        CHECK(can_btr_for_bitrate(123456, &b0, &b1) != 0);
    }
    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
