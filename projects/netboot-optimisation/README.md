# Netboot optimisation

This WKUP R5F experiment runs netboot's FreeRTOS receive and SHA-256
workers against deterministic UDP traffic. Verified windows return to the
DDR pool. The image has its own benchmark key and no SD write driver.

The profiler counts cycles while the RX task is scheduled, including
interrupts and instrumentation. It separates DMA descriptors, cache
invalidation, protocol parsing, the UDP checksum, HMAC and payload copying.

The AM67A Common Platform Switch (CPSW3G) reports the UDP checksum in the
receive descriptor. The lab accepts hardware validation only for an
unfragmented IPv4 UDP packet with a complete sum and no error. Otherwise
it checks nonzero UDP checksums in software. Window SHA-256 and HMAC
remain enabled in every mode.

On BeagleY-AI, software agreed with all 49,935 CPSW checksum results in a
64 MiB comparison. Offloading the checksum moved much of the measured
cost to the first payload read in the copy loop. Prefetching two 32-byte
cache lines ahead reduced the copy cost from 7,905 to 4,798 cycles per
packet.

In those two profiled runs, authenticated RX increased from **58.74 MiB/s**
to **70.27 MiB/s**. Timing starts before requesting the first window and
ends when the last verified window drains. Link setup, negotiation and
SD writes are excluded.
