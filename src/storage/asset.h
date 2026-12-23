#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef bool (*FileRead)(void *file, uint8_t *dest, uint32_t bytes);
bool assetVerified(const uint8_t *data, uint32_t bytes, const uint8_t expected[32]);
/* Caller publishes the destination only after successful verification. */
bool assetRead(FileRead read, void *file, uint32_t length, uint8_t *dst,
               size_t capacity, uint32_t expected, const uint8_t sha[32]);
