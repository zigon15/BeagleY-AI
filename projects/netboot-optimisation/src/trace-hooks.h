#pragma once
/* Only the lab's private FreeRTOS kernel is compiled with these hooks. */
#ifndef __ASSEMBLER__
void rxSwitchedOut(const void *task);
void rxSwitchedIn(const void *task);
#define traceTASK_SWITCHED_OUT() rxSwitchedOut(pxCurrentTCB)
#define traceTASK_SWITCHED_IN() rxSwitchedIn(pxCurrentTCB)
#endif
