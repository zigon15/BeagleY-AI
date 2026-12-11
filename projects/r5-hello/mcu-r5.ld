ENTRY(_start)

MEMORY {
    TCM (rx) : ORIGIN = 0, LENGTH = 32K
    /* BeagleY-AI MCU R5F0_0 reserved DDR; the preceding 1 MiB is for DMA. */
    DDR (rw) : ORIGIN = 0xa1100000, LENGTH = 15M
}

SECTIONS {
    .text : { *(.vectors) *(.text*) *(.rodata*) } > TCM
    _stack_top = ORIGIN(TCM) + LENGTH(TCM);
    ASSERT(SIZEOF(.text) + 1024 <= LENGTH(TCM), "No space for the R5 stack")
    .resource_table : { KEEP(*(.resource_table)) } > DDR
    .trace (NOLOAD) : ALIGN(256) { *(.trace) } > DDR
}
