#include "sample.h"
#include <kernel/dpl/CacheP.h>
#include <string.h>

/* Both files are part of the authenticated WKUP image. Copy them to the
 * C75's read-only model region before publishing the service-ready flag. */
__asm__(".pushsection .rodata.model,\"a\"\n"
        ".balign 128\n.global netStart\nnetStart:\n.incbin \"../dsp/net.bin\"\n"
        ".balign 128\n.global ioStart\nioStart:\n.incbin \"../dsp/io.bin\"\n.popsection\n");
extern const uint8_t netStart[], ioStart[];

void sampleStart(void)
{
    memcpy((void *)NET_BASE,netStart,4362068);
    memcpy((void *)IO_BASE,ioStart,378392);
    CacheP_wbAll(CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
}
