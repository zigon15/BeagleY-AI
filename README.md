# BeagleY-AI experiments

These projects explore how the BeagleY-AI's TI AM67A divides work between
the Cortex-A53 application processors, Cortex-R5F real-time cores and C75
digital signal processors. Each project produces its own bootable SD card image.
All projects share a 1 Mbaud console on the board's 3-pin JST debug connector (MAIN_UART0).

| Project | What it explores |
| --- | --- |
| [base-linux](projects/base-linux/) | A minimal Linux system on the Cortex-A53 cluster, from boot firmware to a native C application. |
| [debian-linux](projects/debian-linux/) | Headless BeagleY-AI Debian IoT with SSH, code-server and a project-built TI kernel. |
| [r5-hello](projects/r5-hello/) | How Linux starts bare-metal MCU R5F firmware and reads its output through shared memory. |
| [r5-freertos-dsp](projects/r5-freertos-dsp/) | Under 25 ms from secondary bootloader clock start to the first DSP result on 50 consecutive warm restarts. |
| [netboot](projects/netboot/) | An Ethernet boot manager that updates and recovers the SD card using only on-chip SRAM. |
