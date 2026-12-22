# Network Boot Manager

Install a built project over Ethernet while keeping the Boot Manager and
local recovery image on the SD card.

```sh
./projects/netboot/build.py sd
sudo ./flash.py                  # Select netboot for the initial card
./netboot.py debian-linux --stats
```

Boot the board with the server running. After 3 seconds it checks for an
update. In `./uart.sh`, press **Enter** to boot locally, **n** to update
immediately or **l** to restore recovery firmware. Press **c** for the
`net>` console. `bench` measures read-only reception; `benchloop` cycles
the sample through reserved SD scratch space.

FreeRTOS on the WKUP R5F overlaps Ethernet reception, hardware SHA-256 and
SD writes using a 16 MiB DDR ring. It authenticates each window before
writing and verifies each changed file from SD before committing.

On BeagleY-AI with a Wi-Fi host, three 64 MiB development runs measured
**53.5 MB/s median** from RX start through the final scratch write.
The test reuses 1 MiB of SD space and excludes readback and restoration.
