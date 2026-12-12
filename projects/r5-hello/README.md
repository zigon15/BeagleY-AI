# R5 Hello

Linux starts a bare-metal program on the MCU Cortex-R5F through `remoteproc`.
The R5F runs from tightly coupled memory, writes a greeting into shared DDR
and waits for an interrupt. Its [startup code](src/start.S) and
[C firmware](src/main.c) need neither an RTOS nor a C standard library.

Linux keeps control of the serial console. The firmware describes its
128-byte trace buffer in a resource table, and a Linux service reads the
message through `remoteproc` and prints it on the console.
