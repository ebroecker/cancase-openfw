/* Shared HAL stubs for BOTH host-test binaries (hermetic: no MMIO). */
#include "cancase/board_hal.h"

void hal_busy_wait_ms(uint32_t ms) { (void)ms; }
uint32_t hal_ltick(void) { return 0; }
hal_status_t hal_engine_channel_flow(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_doorbell_dances(void) { return HAL_OK; }
hal_status_t hal_engine_dir_masks(unsigned c) { (void)c; return HAL_OK; }
void hal_transceiver_enable(unsigned c) { (void)c; }
void hal_transceiver_disable(unsigned c) { (void)c; }
hal_status_t hal_e0_cleanup(void) { return HAL_OK; }
hal_status_t hal_pio_can_pins(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_engine_warm_values(void) { return HAL_OK; }
hal_status_t hal_doorbell_channel(unsigned c) { (void)c; return HAL_OK; }
hal_status_t hal_aic_sja_clear(unsigned c) { (void)c; return HAL_OK; }

/* usb_backend_slcan.c references the identity string from main.c; the
 * host tests never link main.c, so provide it here. */
#include <stddef.h>
const char fw_ident[] __attribute__((used)) = "vibe-openfw host-test";

/* test_slcan links usb_backend_slcan.c, dessen op-0x44-Handler
 * hal_init_step referenziert (Host-Tests rufen den Op nie auf). */
hal_status_t hal_init_step(unsigned step) { (void)step; return HAL_OK; }
