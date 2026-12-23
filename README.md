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
| [r5-freertos-hdmi](projects/r5-freertos-hdmi/) | Two R5Fs handle camera capture and 1080p HDMI. A C75 runs seven TIDL networks for detection, tracking, segmentation, classification, depth and pose. |
| [r5-freertos-camera](projects/r5-freertos-camera/) | Headless IMX219 capture with hardware ISP and a single-pixel luminance probe. |
| [r5-freertos-preview](projects/r5-freertos-preview/) | DSS scans the camera's NV12 buffers directly with the graphics plane disabled. |
| [r5-freertos-plots](projects/r5-freertos-plots/) | The MCU R5F plots two animated signals and presents them at VSync. |
| [r5-freertos-inference](projects/r5-freertos-inference/) | A signed, self-contained DeepLab benchmark runs on the C75 and MMA. |
| [r5-sha256](projects/r5-sha256/) | An SRAM-only WKUP R5F test of SA3UL hardware hashing against mbedTLS, including fragmented messages larger than 4 GiB. |
| [netboot](projects/netboot/) | A FreeRTOS Ethernet Boot Manager on the WKUP R5F with DDR buffering, verified SD updates and SRAM-based local recovery. |
| [netboot-optimisation](projects/netboot-optimisation/) | A read-only Ethernet benchmark that measures R5 receive cycles and compares software UDP checksums, CPSW offload and DDR prefetching. |
