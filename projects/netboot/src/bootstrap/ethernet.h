#ifndef NETBOOT_ETHERNET_H
#define NETBOOT_ETHERNET_H

#include <stdbool.h>
#include <stdint.h>

#define FRAME_SIZE 1536
#ifdef NETBOOT_RTOS
#define RX_COUNT 512U
#else
#define RX_COUNT 26U
#endif
#define RX_PAD 6U  /* Align IPv4 and the payload after the 56-byte v4 header. */
uint64_t microseconds(void);
bool ethernet_open(uint8_t mac[6]);
void ethernet_close(void);
/* Data requests are copied into a private DMA frame. Control traffic waits
 * for completion. Borrowed RX frames are valid until the next receive. */
bool ethernet_request(const uint8_t *frame, unsigned length);
bool ethernet_send(uint8_t frame[FRAME_SIZE], unsigned length);
unsigned ethernet_receive(const uint8_t **frame);
uint32_t milliseconds(void);

#endif
