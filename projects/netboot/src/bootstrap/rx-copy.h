#pragma once
#include <stdint.h>
#include <string.h>

/* TI's size-optimised runtime memcpy is bytewise. */
static inline void copy_line(uint8_t *dest, const uint8_t *src)
{
#ifdef __clang__
    __builtin_memcpy_inline(dest, src, 32);
#else
    __builtin_memcpy(dest, src, 32);
#endif
}

/* Keep the R5F's 32-byte load/store loop separate from the parser to
 * avoid register spills. Never prefetch outside the completed payload. */
static __attribute__((noinline)) void copy_payload(uint8_t *restrict dest,
    const uint8_t *restrict src, unsigned n, unsigned lines)
{
    dest = __builtin_assume_aligned(dest, 8);
    src = __builtin_assume_aligned(src, 8);
    unsigned lead = lines * 32;
#ifdef __clang__
#pragma clang loop unroll(disable)
#endif
    while (lead && n > lead) {
        __builtin_prefetch(src + lead, 0, 3);
        copy_line(dest, src);
        src += 32;
        dest += 32;
        n -= 32;
    }
    while (n >= 32) {
        copy_line(dest, src);
        src += 32;
        dest += 32;
        n -= 32;
    }
    if (n) memcpy(dest, src, n);
}
