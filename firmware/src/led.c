/* Cooperative LED clear manager. Dedicated event counters make every set
 * visible even when entry and recovery happen between two task passes. */
#include "cancase/led.h"
#include "cancase/candriver_internal.h"

typedef struct {
    uint32_t rx_events;
    uint32_t tx_events;
    uint32_t err_events;
    uint32_t rx_hold_start;
    uint32_t tx_hold_start;
    uint32_t err_hold_start;
    uint8_t pending;
} led_channel_state_t;

static led_channel_state_t led_state[2];

void led_task(void)
{
    uint32_t now = hal_led_millis();

    for (unsigned ch = 0; ch < 2; ch++) {
        led_channel_state_t *s = &led_state[ch];
        uint32_t rx_events = ctx[ch].rx_led_event_count;
        uint32_t tx_events = ctx[ch].tx_led_event_count;
        uint32_t err_events = ctx[ch].err_led_event_count;
        uint8_t clear_mask = 0;

        if (rx_events != s->rx_events) {
            s->rx_hold_start = ctx[ch].rx_led_event_ms;
            s->pending |= LED_RX;
        }
        if (tx_events != s->tx_events) {
            s->tx_hold_start = ctx[ch].tx_led_event_ms;
            s->pending |= LED_TX;
        }
        if (err_events != s->err_events) {
            s->err_hold_start = ctx[ch].err_led_event_ms;
            s->pending |= LED_ERR;
        }
        s->rx_events = rx_events;
        s->tx_events = tx_events;
        s->err_events = err_events;

        if ((s->pending & LED_RX) &&
            (uint32_t)(now - s->rx_hold_start) >= LED_HOLD_MS)
            clear_mask |= LED_RX;
        if ((s->pending & LED_TX) &&
            (uint32_t)(now - s->tx_hold_start) >= LED_HOLD_MS)
            clear_mask |= LED_TX;
        /* Persistent passive/bus-off inhibits clear. Entry plus recovery
         * between passes is still a new event and receives a full hold. */
        if ((s->pending & LED_ERR) && ctx[ch].err == CAN_ERR_ACTIVE &&
            (uint32_t)(now - s->err_hold_start) >= LED_HOLD_MS)
            clear_mask |= LED_ERR;

        if (clear_mask != 0u) {
            LED_CLEAR_RAW((can_channel_t)ch, clear_mask);
            s->pending &= (uint8_t)~clear_mask;
        }
    }
}

#ifdef HOST_TESTS
void led_test_reset(void)
{
    for (unsigned ch = 0; ch < 2; ch++)
        led_state[ch] = (led_channel_state_t){0};
}
#endif
