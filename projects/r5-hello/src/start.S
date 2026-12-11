.syntax unified
.arm
.section .vectors, "ax"
.global _start
_start:
    b reset
    .rept 7
    b .
    .endr

reset:
    cpsid if
    ldr sp, =_stack_top
    bl r5_main
idle:
    wfi
    b idle

.section .note.GNU-stack, "", %progbits
