/* cancase-openfw, Layer 3: host/USB protocol backend interface.
 * The FPGA engine serves USB; we only format. First backend: slcan.
 * gs_usb/CandleLight-compatible backend is the product target
 * (timestamps via ltick-vts, error events from can_status_t).
 */
#ifndef CANCASE_USB_BACKEND_H
#define CANCASE_USB_BACKEND_H

#include "candriver.h"

typedef struct {
    const char *name;
    int (*init)(void);
    void (*poll)(void);                 /* called from the main loop */
    void (*on_rx)(can_channel_t ch, const can_frame_t *f);
    void (*on_status)(can_channel_t ch, const can_status_t *s);
    void (*deinit)(void);
} usb_backend_t;

/* Example backend (slcan) and its diagnostic setters live in
 * op_dispatch.h; the GS-USB variant is on the roadmap. */


#endif /* CANCASE_USB_BACKEND_H */
