# Network Boot Manager

Install a built project over Ethernet while keeping the Boot Manager and
local recovery image on the SD card.

FreeRTOS on the WKUP R5F overlaps Ethernet reception, hardware SHA-256 and
SD writes using a 16 MiB DDR ring. CPSW3G validates UDP checksums, with
software verification when the descriptor lacks a conclusive result.
The R5F prefetches two 32-byte cache lines ahead during the payload copy.
Each window is authenticated before writing and each changed file is
verified from SD before committing.

After self-tests, SA3UL hashes files from 8 KiB through 4,194,303 bytes in
one packet using the idle DDR ring. Larger files use one continuous SHA-256
context on MAIN PKTDMA TX0 and RX0/1. The SD controller and SHA engine
alternate between two uncached 4 MiB DDR buffers. Reads of up to 3.5 MiB
overlap hashing and shorten near the end to reduce the final wait.
The digest covers the exact file length, excluding sector padding.

Cached boots and recovery use software. If the accelerator rejects a packet
and DMA has drained, the manager restarts verification from byte zero in
software. A digest mismatch or ambiguous DMA completion stops installation.

On BeagleY-AI, verifying the first **5.25 GiB** of SD partition 2 took
**58.73 s (91.54 MiB/s)** with no software fallback. Timing starts at the
first read and ends after comparison with an mbedTLS reference digest.
The reference pass, setup, download and SD writes are excluded.

On BeagleY-AI with a Wi-Fi host, three 64 MiB development runs measured
**64.23 MiB/s median** from RX start through the final scratch write.
The test reuses 1 MiB of SD space and excludes readback and restoration.
