# R5 SHA-256

This SRAM-only WKUP R5F firmware compares the AM67A SA3UL authentication
engine with mbedTLS. It tests known digests, independent messages and
continuous streams. The lab and the Boot Manager both use the first MAIN
PKTDMA SAUL channel group, assigned to the WKUP R5F while the A53s are idle.

On BeagleY-AI, TX1 with RX2/3 rejected the first fragment with packet
error 3. Clearing the fragment flag produced a clean completion but only
the last packet's digest in a two-packet test. With TX0, RX0/1 and flow 35,
TI's original descriptors passed. The driver keeps PRIV and PRIVID at zero
and leaves the HSM and DMA credential registers alone.

The 800 MHz WKUP R5F verified a single **4 GiB + 128 KiB** message against
an independent SHA-256 vector in **32.117 s (127.53 MiB/s)**. Timing runs
from the first submission through collection of the last of 32,769 packets,
including cache maintenance and polling. Data preparation, digest comparison
and UART output are excluded.

Five other streams of changing data, from 1 MiB through 1 GiB + 513 bytes,
matched mbedTLS. Each stream uses one MCU+ context with a 64-bit bit count.
Independent messages up to 65,535 bytes reuse an immutable Linux context.

The driver verifies all eight TISCI resource assignments before configuring
DMA. A rejected packet retires its context. Ambiguous completions require
a reset.
