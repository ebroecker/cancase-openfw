/* CANcase XL channel LEDs, proven OEM halfword registers (fw.dis 8.7.16). */
#ifndef CANCASE_LED_H
#define CANCASE_LED_H

#include "cancase/candriver.h"

#define LED_CH0_ADDR  0x04000112UL
#define LED_CH1_ADDR  0x04000152UL
#define LED_RX        0x01u
#define LED_TX        0x02u
#define LED_ERR       0x04u
#define LED_ALL       (LED_RX | LED_TX | LED_ERR)

/* 75 ms hold; the cooperative task runs every 10 loop ticks (~7.5 ms).
 * hal_led_millis() includes busy-wait time and is independent of frame ltick. */
#define LED_HOLD_MS       75u
#define LED_ADDR(ch)      ((ch) == CAN_CH0 ? LED_CH0_ADDR : LED_CH1_ADDR)

#ifdef HOST_TESTS
#define LED_EVENT_MS  (host_led_ms)
#define HOST_LED_ACCESS_LOG_MAX  256u
extern unsigned host_led_access_count;
extern uint32_t host_led_access_addr[HOST_LED_ACCESS_LOG_MAX];
extern uint16_t host_led_access_value[HOST_LED_ACCESS_LOG_MAX];
extern uint8_t host_led_access_width[HOST_LED_ACCESS_LOG_MAX];
extern uint8_t host_led_access_write[HOST_LED_ACCESS_LOG_MAX];
uint16_t host_led_read(uint32_t addr);
void host_led_write(uint32_t addr, uint16_t value);
#define LED_READ_REG(ch)   host_led_read(LED_ADDR(ch))
#define LED_WRITE_REG(ch, value)  host_led_write(LED_ADDR(ch), (value))
#else
#define LED_EVENT_MS  (hal_led_ms_now)
#define LED_READ_REG(ch)   (*((volatile uint16_t *)(uintptr_t)LED_ADDR(ch)))
#define LED_WRITE_REG(ch, value) do { \
    *((volatile uint16_t *)(uintptr_t)LED_ADDR(ch)) = (uint16_t)(value); \
} while (0)
#endif

/* Hot internal paths use these macros only with call-site-proven channels
 * and masks. Public led_set/led_clear below perform validation first. */
#define LED_SET_RAW(ch, mask) do { \
    uint16_t led_old_ = LED_READ_REG(ch); \
    uint16_t led_new_ = (uint16_t)(led_old_ | (uint16_t)(mask)); \
    if (led_new_ != led_old_) LED_WRITE_REG(ch, led_new_); \
} while (0)
#define LED_CLEAR_RAW(ch, mask) do { \
    uint16_t led_old_ = LED_READ_REG(ch); \
    uint16_t led_new_ = (uint16_t)(led_old_ & (uint16_t)~(uint16_t)(mask)); \
    if (led_new_ != led_old_) LED_WRITE_REG(ch, led_new_); \
} while (0)

static inline __attribute__((always_inline)) bool led_request_valid(
    can_channel_t ch, uint8_t mask)
{
    return (ch == CAN_CH0 || ch == CAN_CH1) && mask != 0u &&
           (mask & (uint8_t)~LED_ALL) == 0u;
}

/* OEM set mechanism: halfword read/modify/write OR, no byte access and no
 * other register in the window. Invalid requests have no side effect. */
static inline __attribute__((always_inline)) void led_set(
    can_channel_t ch, uint8_t mask)
{
    if (!led_request_valid(ch, mask)) return;
    LED_SET_RAW(ch, mask);
}

/* FW clear manager: the same proven halfword register, RMW AND. Foreign
 * bits and the adjacent window remain untouched. */
static inline __attribute__((always_inline)) void led_clear(
    can_channel_t ch, uint8_t mask)
{
    if (!led_request_valid(ch, mask)) return;
    LED_CLEAR_RAW(ch, mask);
}

/* Cooperative clear manager, called from the main-loop task table. */
void led_task(void);

#ifdef HOST_TESTS
void led_test_reset(void);
#endif

#endif /* CANCASE_LED_H */
