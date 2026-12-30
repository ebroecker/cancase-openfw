/* cancase-openfw: command-dispatch composition interface. */
#ifndef CANCASE_OP_DISPATCH_H
#define CANCASE_OP_DISPATCH_H

#include "usb_backend.h"

/* Backend vtable wired into the main-loop task table. */
extern const usb_backend_t usb_backend_slcan;

/* Initialization results recorded by main.c and reported by op 0x46. */
void usb_backend_diag_set_init(int hal_rc, uint8_t restore_err);
void usb_backend_diag_set_can_init(int rc);
void usb_backend_diag_set_can_init_ch(can_channel_t ch, int rc);

#endif /* CANCASE_OP_DISPATCH_H */
