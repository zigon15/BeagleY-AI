# Base Linux

A minimal Linux system for the BeagleY-AI's Cortex-A53 cluster. A small
[C application](src/main.c) reports the hostname, kernel release and CPU
architecture from userspace.

The project pairs a board-specific device tree and boot firmware with its
own kernel configuration and TI's lightweight root filesystem. The kernel
and its modules come from the same build, and the boot stages share a
1 Mbaud serial console with Linux.
