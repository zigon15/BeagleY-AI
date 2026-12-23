#pragma once
#include <stdint.h>
#include <stddef.h>
#if defined(BUILD_C75X)
#include <c7x.h>
#endif
#if defined(BUILD_C75X) || defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
#include <kernel/dpl/CacheP.h>
#endif

static inline void sharedFence(void)
{
#if defined(BUILD_C75X)
    __memory_fence(__MFENCE_ALL_COLORS);
#elif defined(__arm__)
    __asm__ volatile ("dmb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* Only use on immutable, cache-line isolated buffers. The R5 requests a
 * range; the C75's L1D is small compared to a frame. */
static inline void cachePrepareCpuRead(const void *p, size_t bytes)
{
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
    CacheP_inv((void *)p,bytes,CacheP_TYPE_ALLD);
#else
    (void)p;
    (void)bytes;
#if defined(BUILD_C75X)
    CacheP_wbInvAll(CacheP_TYPE_L1D);
#endif
#endif
    sharedFence();
}

static inline void cachePrepareDeviceRead(void *p, size_t bytes)
{
#if defined(BUILD_WKUP_R5) || defined(BUILD_MCU_R5)
    CacheP_wb(p,bytes,CacheP_TYPE_ALLD);
#else
    (void)p;
    (void)bytes;
#if defined(BUILD_C75X)
    CacheP_wbInvAll(CacheP_TYPE_L1D);
#endif
#endif
    sharedFence();
}
