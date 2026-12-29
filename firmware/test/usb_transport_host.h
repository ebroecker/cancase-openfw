/* Host-only mock interface for usb_transport.c. Not used in target builds. */
#ifndef USB_TRANSPORT_HOST_H
#define USB_TRANSPORT_HOST_H

#include <stdint.h>

#define HOST_USB_TRANSPORT_CTX_SIZE 0x800u

extern uint32_t host_usb_ctx[HOST_USB_TRANSPORT_CTX_SIZE / sizeof(uint32_t)];
extern unsigned host_usb_send_calls;
extern unsigned host_usb_recv_calls;
extern unsigned host_usb_drain_gate_calls;
extern unsigned host_usb_recv_final_pending;
extern int host_usb_recv_status;
extern uint32_t host_usb_recv_length;
/* 1 bildet das reale BC_RECV-Ready-Flag ab (Ausgabe 1 statt voller Laenge). */
extern int host_usb_recv_ready_only;
extern int host_usb_send_stall;

void host_usb_transport_reset(void);
int host_usb_recv(uint32_t *plen);
void host_usb_send(void);
void host_usb_drain_gate(void);
void host_usb_dispatch(void *cmd);

#endif /* USB_TRANSPORT_HOST_H */
