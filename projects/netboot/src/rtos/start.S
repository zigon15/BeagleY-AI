/* Run before TI's _c_int00_sbl establishes the exception stacks. Use
 * only registers; leave the first 4 KiB of both TCM banks untouched. */
    .section ".text.boot","ax",%progbits
    .arm
    .align 2
    .global enableBtcm
    .type enableBtcm,%function
enableBtcm:
    cpsid if
    mrc p15, 0, r0, c9, c1, 0
    bfc r0, #12, #20
    ldr r1, =0x41010000
    orr r0, r0, r1
    orr r0, r0, #1
    mcr p15, 0, r0, c9, c1, 0
    dsb sy
    isb sy
    add r0, r1, #0x1000
    add r1, r1, #0x8000
    mov r2, #0
    mov r3, #0
1:
    strd r2, r3, [r0], #8
    cmp r0, r1
    blo 1b
    dsb sy
    b _c_int00_sbl
