/* Cyclic TX selftest for early hardware bring-up without USB transport. */
#include "cancase/candriver.h"
#include "cancase/selftest.h"

#ifndef CANCASE_NO_SELFTEST
/* SELFTEST TX (first hardware runs, 9.53): cyclic standard frame 0x100,
 * DLC 8, data 55 aa 55 aa 55 aa 55 aa, one frame per ~250 ms
 * (333 lticks at 1330/s). Observable by the stick/oracle on the bus WITHOUT
 * any USB transport, exercising the full proven TX path (SJA + engine + e6).
 * Disable via -DCANCASE_NO_SELFTEST once slcan end-to-end works. */
void task_selftest_tx(void)
{
    static uint16_t presc;
    can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false };
    static const uint8_t pat[8] = { 0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA };
    for (int i = 0; i < 8; i++) f.data[i] = pat[i];
    if (++presc < 333) return;
    presc = 0;
    can_send_frame(CAN_CH0, &f);
}
#endif /* !CANCASE_NO_SELFTEST */
