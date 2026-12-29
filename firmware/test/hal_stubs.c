/* Shared HAL stubs for BOTH host-test binaries (hermetic: no MMIO). */
#include "cancase/board_hal.h"
#include "cancase/led.h"
#include <assert.h>
#include <string.h>

#ifdef HOST_TESTS
uint8_t host_sja_regs[2][HOST_SJA_REG_COUNT];
unsigned host_sja_read_count;
unsigned host_sja_read_log[HOST_SJA_READ_LOG_MAX];
void (*host_sja_write_hook)(unsigned ch, unsigned reg, uint8_t value);
void (*host_sja_read_hook)(unsigned ch, unsigned reg);
unsigned host_hal_event_count;
unsigned host_hal_event_types[HOST_HAL_EVENT_LOG_MAX];
uint32_t host_hal_event_values[HOST_HAL_EVENT_LOG_MAX];
uint16_t host_engine_window[HOST_ENGINE_WINDOW_WORDS];
uint32_t host_ltick;
uint32_t host_led_ms;
unsigned host_led_access_count;
uint32_t host_led_access_addr[HOST_LED_ACCESS_LOG_MAX];
uint16_t host_led_access_value[HOST_LED_ACCESS_LOG_MAX];
uint8_t host_led_access_width[HOST_LED_ACCESS_LOG_MAX];
uint8_t host_led_access_write[HOST_LED_ACCESS_LOG_MAX];
static uint32_t host_led_fraction;

static void host_hal_log(unsigned type, uint32_t value)
{
    if (host_hal_event_count < HOST_HAL_EVENT_LOG_MAX) {
        host_hal_event_types[host_hal_event_count] = type;
        host_hal_event_values[host_hal_event_count] = value;
    }
    host_hal_event_count++;
}

void host_sja_mock_reset(void)
{
    memset(host_sja_regs, 0, sizeof host_sja_regs);
    memset(host_sja_read_log, 0, sizeof host_sja_read_log);
    memset(host_hal_event_types, 0, sizeof host_hal_event_types);
    memset(host_hal_event_values, 0, sizeof host_hal_event_values);
    memset(host_engine_window, 0, sizeof host_engine_window);
    memset(host_led_access_addr, 0, sizeof host_led_access_addr);
    memset(host_led_access_value, 0, sizeof host_led_access_value);
    memset(host_led_access_width, 0, sizeof host_led_access_width);
    memset(host_led_access_write, 0, sizeof host_led_access_write);
    host_ltick = 0;
    host_led_ms = 0;
    host_led_fraction = 0;
    host_led_access_count = 0;
    host_sja_read_count = 0;
    host_hal_event_count = 0;
    host_sja_write_hook = NULL;
    host_sja_read_hook = NULL;
}

uint8_t host_sja_read(unsigned ch, unsigned reg)
{
    uint8_t value;

    if (host_sja_read_hook)
        host_sja_read_hook(ch, reg);
    value = host_sja_regs[ch][reg];
    if (host_sja_read_count < HOST_SJA_READ_LOG_MAX)
        host_sja_read_log[host_sja_read_count] = (ch << 8) | reg;
    host_sja_read_count++;
    /* PeliCAN IR flags are clear-on-read; model that for decode tests. */
    if (reg == 0x03u)
        host_sja_regs[ch][reg] = 0;
    return value;
}

void host_sja_write(unsigned ch, unsigned reg, uint8_t value)
{
    host_sja_regs[ch][reg] = value;
    host_hal_log(HOST_HAL_EV_SJA_WRITE,
                 ((uint32_t)ch << 24) | ((uint32_t)reg << 8) | value);
    if (host_sja_write_hook)
        host_sja_write_hook(ch, reg, value);
}

static void host_led_log(uint32_t addr, uint16_t value, uint8_t write)
{
    unsigned index = host_led_access_count;

    if (index < HOST_LED_ACCESS_LOG_MAX) {
        host_led_access_addr[index] = addr;
        host_led_access_value[index] = value;
        host_led_access_width[index] = 16;
        host_led_access_write[index] = write;
    }
    host_led_access_count++;
}

uint16_t host_led_read(uint32_t addr)
{
    uint16_t value;

    /* Literal independent check: no other window register is legal here. */
    assert(addr == 0x04000112UL || addr == 0x04000152UL);
    value = host_engine_window[(addr - ENGINE_BASE) / 2u];
    host_led_log(addr, value, 0);
    return value;
}

void host_led_write(uint32_t addr, uint16_t value)
{
    assert(addr == 0x04000112UL || addr == 0x04000152UL);
    host_engine_window[(addr - ENGINE_BASE) / 2u] = value;
    host_led_log(addr, value, 1);
}
#endif

void hal_busy_wait_ms(uint32_t ms) {
#ifdef HOST_TESTS
    host_hal_log(HOST_HAL_EV_WAIT_MS, ms);
    host_led_ms += ms;
#else
    (void)ms;
#endif
}
uint32_t hal_ltick(void) {
#ifdef HOST_TESTS
    return host_ltick;
#else
    return 0;
#endif
}
uint32_t hal_ltick_from(uint32_t since) { return hal_ltick() - since; }
uint32_t hal_led_millis(void) {
#ifdef HOST_TESTS
    return host_led_ms;
#else
    return 0;
#endif
}
void hal_ltick_step(void) {
#ifdef HOST_TESTS
    host_ltick++;
    host_led_fraction = hal_led_fraction_step(host_led_fraction, &host_led_ms);
#endif
}
hal_status_t hal_engine_channel_flow(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_doorbell_dances(void) { return HAL_OK; }
hal_status_t hal_engine_dir_masks(unsigned c, bool preserve) { (void)c; (void)preserve; return HAL_OK; }
void hal_transceiver_enable(unsigned c) {
#ifdef HOST_TESTS
    host_hal_log(HOST_HAL_EV_XCVR_ENABLE, c);
#else
    (void)c;
#endif
}
void hal_transceiver_disable(unsigned c) {
#ifdef HOST_TESTS
    host_hal_log(HOST_HAL_EV_XCVR_DISABLE, c);
#else
    (void)c;
#endif
}
hal_status_t hal_e0_cleanup(void) { return HAL_OK; }
hal_status_t hal_pio_can_pins(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_warm_values(unsigned c, bool preserve) { (void)c; (void)preserve; return HAL_OK; }
hal_status_t hal_doorbell_channel(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_aic_sja_clear(unsigned c) {
#ifdef HOST_TESTS
    host_hal_log(HOST_HAL_EV_AIC_CLEAR, c);
#else
    (void)c;
#endif
    return HAL_OK;
}

/* usb_backend_slcan.c references the identity string from main.c; the
 * host tests never link main.c, so provide it here. */
#include <stddef.h>
const char fw_ident[] __attribute__((used)) = "vibe-openfw host-test";

/* test_slcan links usb_backend_slcan.c, dessen op-0x44-Handler
 * hal_init_step referenziert (Host-Tests rufen den Op nie auf). */
hal_status_t hal_init_step(unsigned step) { (void)step; return HAL_OK; }
