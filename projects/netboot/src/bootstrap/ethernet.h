#ifndef NETBOOT_ETHERNET_H
#define NETBOOT_ETHERNET_H

#include <stdbool.h>
#include <stdint.h>

#define FRAME_SIZE 1536
#define RX_COUNT 18U
#define RX_PAD 2U  /* Align IPv4 and the authenticated payload in the DMA buffer. */
uint32_t microseconds(void);
bool ethernet_open(uint8_t mac[6]);
void ethernet_close(void);
/* TX is synchronous and uses the caller's dedicated, aligned frame in place.
 * The borrowed RX frame is read-only until the next receive or close. */
bool ethernet_send(uint8_t frame[FRAME_SIZE], unsigned length);
unsigned ethernet_receive(const uint8_t **frame);
uint32_t milliseconds(void);

#endif
