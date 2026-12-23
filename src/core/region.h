#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

enum { MEMORY_CACHED = 1, MEMORY_DEVICE = 2, MEMORY_READONLY = 4 };
typedef struct {
    uintptr_t base;
    size_t bytes, alignment;
    unsigned flags;
} MemoryRegion;

static inline bool regionsValid(const MemoryRegion *r, size_t count)
{
    if (!r || !count) return false;
    for (size_t i = 0; i < count; ++i) {
        uintptr_t a = r[i].base;
        size_t n = r[i].bytes, align = r[i].alignment;
        if (!a || !n || !align || (align & (align-1)) || ((a | n) & (align-1)) ||
            n > UINTPTR_MAX-a || (r[i].flags & ~(MEMORY_CACHED|MEMORY_DEVICE|MEMORY_READONLY)))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (a < r[j].base+r[j].bytes && r[j].base < a+n) return false;
    }
    return true;
}

typedef struct { uintptr_t next, end; } Arena;

static inline void *arenaReserve(Arena *arena, size_t bytes, size_t alignment)
{
    if (!arena || !bytes || !alignment || (alignment & (alignment-1))) return NULL;
    uintptr_t start = (arena->next+alignment-1) & ~(uintptr_t)(alignment-1);
    if (start < arena->next || start >= arena->end || bytes > arena->end-start) return NULL;
    arena->next = start+bytes;
    return (void *)start;
}
