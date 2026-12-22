# Network Boot Manager

The Boot Manager runs on the WKUP Cortex-R5F entirely from on-chip SRAM.
It can install Linux or FreeRTOS images over Ethernet even when the
installed project cannot boot or initialize DDR.

The [updater](src/bootstrap/update.c) uses two 128 KiB buffers to overlap
network reception, hashing and SD writes. It authenticates transfers with
HMAC-SHA256 and verifies the data read back from the card before marking
an installation complete.

The R5F keeps up to 24 packets in flight across 26 receive descriptors.
It can process incoming data while the Ethernet DMA sends the next request.
The receive benchmark times the first data request through the last verified
chunk, with optional cycle counts for polling, packet handling and hashing.

The Boot Manager and a local recovery image occupy separate regions of the
card, so replacing a project preserves both recovery paths.

Protocol v4 uses 64-bit byte offsets and lengths for every artifact. The
updater checks the root filesystem against the card's actual partition
before writing, while the recovery image stays compact.

The Boot Manager tunes MMC1 up to SDR104 at 200 MHz. It checks recovery
sectors against a 25 MHz reference and tests both DMA buffers before
writing. It restores 3.3 V signaling before handing the card back to ROM.

Installation statistics time successful SD payload writes, including work
overlapped with DMA. A separate test writes 16 MiB in 128 KiB blocks over
a reserved 1 MiB area before P3. It excludes preflight and final readback
from the timed interval. Card caching can affect this small-area test.
