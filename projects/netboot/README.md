# Network Boot Manager

The Boot Manager runs on the WKUP Cortex-R5F entirely from on-chip SRAM.
It can install Linux or FreeRTOS images over Ethernet even when the
installed project cannot boot or initialize DDR.

The [updater](src/bootstrap/update.c) uses two 128 KiB buffers to overlap
network reception, hashing and SD writes. It authenticates transfers with
HMAC-SHA256 and verifies the data read back from the card before marking
an installation complete.

The Boot Manager and a local recovery image occupy separate regions of the
card, so replacing a project preserves both recovery paths.
