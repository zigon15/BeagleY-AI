# FreeRTOS on the WKUP R5F and C75 DSP

The 800 MHz WKUP Cortex-R5F runs the application alongside TI's Device
Manager. A 1 GHz C75 DSP sums a 16-element vector in shared DDR and signals
the R5F by interrupt when the result is ready. Both cores run tickless FreeRTOS.

## Startup on BeagleY-AI

**All 50 consecutive warm restarts returned the correct sum in under 25 ms.**
The median of 24.251 ms was 79% below the original 115.197 ms measurement.

| Measurement | Time |
| --- | ---: |
| First DSP result, minimum | 24.209 ms |
| First DSP result, median | 24.251 ms |
| First DSP result, maximum | 24.728 ms |
| All FreeRTOS tasks created, median | 26.673 ms |
| DSP request to reply, median | 34 µs |

Startup timing begins when the project's secondary bootloader starts its
clock and ends when the WKUP R5F reads the DSP result. It excludes ROM and
Boot Manager execution. Task creation is timed separately from the same start.

## Why a slower SD clock booted faster

DDR training alone took about 19.3 ms. The [bootloader](src/sbl/main.c)
reuses the SD card session left by ROM and switches to 50 MHz, avoiding
the voltage change and tuning needed for 200 MHz. While DDR trains, DMA
loads the signed application into on-chip SRAM, the R5F powers up the DSP
and TI's system firmware authenticates the image.

The DSP then starts while the bootloader loads the R5F application.
Once FreeRTOS starts, the [first DSP request](src/mcu/main.c) runs alongside
[Device Manager initialization](src/mcu/startup.c).

## Idle behavior

The WKUP R5F spent 99.9% of a measured idle interval asleep. It uses `WFI`,
and the C75 uses `IDLE` between requests. The MCU R5F, MAIN R5F, Cortex-A53
cluster, second DSP and GPU stay off. The SD controller powers down after loading.
