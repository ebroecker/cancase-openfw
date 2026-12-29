/* Host-only transport mock: 64-byte chunks and cooperative reply drain. */
#include "usb_transport_host.h"

#include <stddef.h>
#include <string.h>

uint32_t host_usb_ctx[HOST_USB_TRANSPORT_CTX_SIZE / sizeof(uint32_t)];
unsigned host_usb_send_calls;
unsigned host_usb_recv_calls;
unsigned host_usb_drain_gate_calls;
unsigned host_usb_recv_final_pending;
int host_usb_recv_status;
uint32_t host_usb_recv_length;
int host_usb_recv_ready_only;
int host_usb_send_stall;

static int final_chunk_pending;

static uint32_t *reg32(uint32_t off)
{
    return &host_usb_ctx[off / sizeof(uint32_t)];
}

void host_usb_transport_reset(void)
{
    memset(host_usb_ctx, 0, sizeof host_usb_ctx);
    host_usb_send_calls = 0;
    host_usb_recv_calls = 0;
    host_usb_drain_gate_calls = 0;
    host_usb_recv_final_pending = 0;
    host_usb_recv_status = 0;
    host_usb_recv_length = 0;
    host_usb_recv_ready_only = 0;
    host_usb_send_stall = 0;
    final_chunk_pending = 0;
}

int host_usb_recv(uint32_t *plen)
{
    host_usb_recv_calls++;
    if (final_chunk_pending)
        host_usb_recv_final_pending++;
    if (host_usb_recv_status != 0 || host_usb_recv_length == 0u) {
        *plen = 0;
        return host_usb_recv_status;
    }
    *plen = host_usb_recv_ready_only ? 1u : host_usb_recv_length;
    host_usb_recv_length = 0; /* command consumed */
    return 0;
}

void host_usb_send(void)
{
    uint32_t *pen = reg32(0x728);
    uint32_t *act = reg32(0x72c);
    int service_send = (*act == 1u);

    host_usb_send_calls++;
    if (!host_usb_send_stall) {
        if (*pen > 64u) {
            *pen -= 64u;
        } else {
            *pen = 0;
            /* Nur ein finaler Service-Chunk braucht das ausdrueckliche
             * Post-Gate. Der initiale Einzelchunk behaelt sein altes
             * Main-Loop-Verhalten und wird hier nicht kuenstlich verzoegert. */
            if (service_send)
                final_chunk_pending = 1;
        }
    }
    *act = 1;
}

void host_usb_drain_gate(void)
{
    host_usb_drain_gate_calls++;
    final_chunk_pending = 0; /* FIFO hat waehrend der Pause entleert */
}

void host_usb_dispatch(void *cmd)
{
    (void)cmd;
}
