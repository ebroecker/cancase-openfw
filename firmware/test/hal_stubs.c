/* Shared HAL stubs for BOTH host-test binaries (hermetic: no MMIO). */
#include "cancase/board_hal.h"
#include <string.h>

#ifdef HOST_TESTS
uint8_t host_sja_regs[2][HOST_SJA_REG_COUNT];
unsigned host_sja_read_count;
unsigned host_sja_read_log[HOST_SJA_READ_LOG_MAX];
void (*host_sja_write_hook)(unsigned ch, unsigned reg, uint8_t value);

void host_sja_mock_reset(void)
{
    memset(host_sja_regs, 0, sizeof host_sja_regs);
    memset(host_sja_read_log, 0, sizeof host_sja_read_log);
    host_sja_read_count = 0;
    host_sja_write_hook = NULL;
}

uint8_t host_sja_read(unsigned ch, unsigned reg)
{
    uint8_t value = host_sja_regs[ch][reg];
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
    if (host_sja_write_hook)
        host_sja_write_hook(ch, reg, value);
}
#endif

void hal_busy_wait_ms(uint32_t ms) { (void)ms; }
uint32_t hal_ltick(void) { return 0; }
hal_status_t hal_engine_channel_flow(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_doorbell_dances(void) { return HAL_OK; }
hal_status_t hal_engine_dir_masks(unsigned c, bool preserve) { (void)c; (void)preserve; return HAL_OK; }
void hal_transceiver_enable(unsigned c) { (void)c; }
void hal_transceiver_disable(unsigned c) { (void)c; }
hal_status_t hal_e0_cleanup(void) { return HAL_OK; }
hal_status_t hal_pio_can_pins(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_warm_values(unsigned c, bool preserve) { (void)c; (void)preserve; return HAL_OK; }
hal_status_t hal_doorbell_channel(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_aic_sja_clear(unsigned c) { (void)c; return HAL_OK; }

/* usb_backend_slcan.c references the identity string from main.c; the
 * host tests never link main.c, so provide it here. */
#include <stddef.h>
const char fw_ident[] __attribute__((used)) = "vibe-openfw host-test";

/* test_slcan links usb_backend_slcan.c, dessen op-0x44-Handler
 * hal_init_step referenziert (Host-Tests rufen den Op nie auf). */
hal_status_t hal_init_step(unsigned step) { (void)step; return HAL_OK; }
