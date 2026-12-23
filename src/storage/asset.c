#include "asset.h"
#include <mbedtls/sha256.h>
#include <string.h>

bool assetVerified(const uint8_t *data, uint32_t bytes, const uint8_t expected[32])
{
    uint8_t hash[32];
    return data && bytes && expected && !mbedtls_sha256_ret(data,bytes,hash,0) &&
           !memcmp(hash,expected,sizeof(hash));
}

bool assetRead(FileRead read, void *file, uint32_t length, uint8_t *dst,
               size_t capacity, uint32_t expected, const uint8_t sha[32])
{
    if (!read || !dst || !sha || !length || length != expected || length > capacity) return false;
    for (uint32_t pos = 0; pos < length;) {
        uint32_t n = length-pos;
        if (n > 65536) n = 65536;
        if (!read(file,dst+pos,n)) return false;
        pos += n;
    }
    return assetVerified(dst,length,sha);
}
