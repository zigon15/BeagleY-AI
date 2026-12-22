# R5 SHA-256

This SRAM-only WKUP R5F firmware compares the AM67A SA3UL authentication
engine with mbedTLS. It checks known digests, fragmented transfers and a
stream crossing 4 GiB. The accelerator uses nonsecure packet DMA resources
assigned solely in this image. The Boot Manager and recovery image remain
independent of the experiment.

On the BeagleY-AI, a 1 KiB message matched mbedTLS with TI's Linux
context format, nonsecure PRIV=0 and PRIVID=0, and explicit RX flow 43.
The default route returned the same digest with the flow tag 0x3fff.
The firmware reuses an immutable Linux context for single packets up to
65,535 bytes. Larger packets use the MCU+ format with a 64-bit bit count.
For eight independent 128 KiB messages the 800 MHz WKUP R5F measured
122.97 MiB/s with SA3UL and 21.52 MiB/s with mbedTLS. The 84 KiB
netboot window measured 117.25 MiB/s with SA3UL.

The original fragmented operation returned packet error 3 on the first
fragment. The lab compares five descriptor variants on small messages,
equal fragments and a short final packet. Each must match mbedTLS for the
whole message before selection for further streaming tests.

The descriptor diagnostic separates context ID parity from submission order
and checks TI Linux eviction, destination and flow conventions against
mbedTLS. TISCI resource assignments identify allocated rings and channels.
Packet privilege attributes remain unverified when ring credentials are
unreadable. The diagnostic leaves those registers unchanged.

The SRAM placement experiment reserves the last 3 KiB of the receive
buffer for MCU contexts until reset. A rejected packet remains a failure
even when its trailer matches the software digest.
After both DMA descriptors return and both rings drain, the next attempt
uses a fresh context. Ambiguous completions require a reset.

Throughput covers each hash call through digest completion, including
context setup or reuse, DMA submission, cache maintenance and polling.
Input generation, reference checks and UART reporting are outside the timer.
