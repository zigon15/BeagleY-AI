#include "model_store.h"
#include <string.h>

bool modelReadFile(FileRead read, void *file, uint32_t length, uint8_t *dst,
                   uint32_t expected, const uint8_t sha[32])
{
    return assetRead(read,file,length,dst,MODEL_CACHE_BYTES,expected,sha);
}

const char *modelMount(ModelStore *s, ModelRead read, uint32_t capacity)
{
    static const uint8_t expected[32] = MODEL_CATALOG_SHA256;
    memset(s,0,sizeof(*s));
    uint8_t *index = (uint8_t *)&s->catalog;
    if (capacity < CATALOG_BYTES/MODEL_SECTOR || !read(0,CATALOG_BYTES/MODEL_SECTOR,index))
        return "P2 catalog read";
    /* Authenticate every offset and payload digest against the signed
     * application before using a single value from the catalog. */
    const ModelCatalog *c = &s->catalog;
    if (!assetVerified(index,CATALOG_BYTES,expected) || memcmp(c->magic,"BYAIMD01",8) ||
        c->count != MODEL_COUNT) return "P2 catalog mismatch";
    if (c->sectors != capacity || c->sectors > MODEL_CACHE_BYTES/MODEL_SECTOR)
        return "invalid models.bin size";
    uint32_t end = CATALOG_BYTES/MODEL_SECTOR;
    for (unsigned i = 0; i < MODEL_COUNT; ++i) {
        const ModelEntry *e = &c->entries[i];
        if (!e->bytes || e->sector < end || e->sector >= c->sectors ||
            e->bytes > (c->sectors-e->sector)*MODEL_SECTOR)
            return "invalid P2 model extent";
        end = e->sector+(e->bytes+MODEL_SECTOR-1)/MODEL_SECTOR;
    }
    s->mounted = true;
    return NULL;
}

const char *modelFetch(ModelStore *s, ModelRead read, uint8_t *cache, unsigned index)
{
    if (!s->mounted || index >= MODEL_COUNT) return "invalid model request";
    if (s->loaded[index]) return NULL;
    const ModelEntry *e = &s->catalog.entries[index];
    uint8_t *data = cache+e->sector*MODEL_SECTOR;
    uint32_t blocks = (e->bytes+MODEL_SECTOR-1)/MODEL_SECTOR;
    for (uint32_t pos = 0; pos < blocks;) {
        uint32_t n = blocks-pos;
        if (n > 128) n = 128;
        if (!read(e->sector+pos,n,data+pos*MODEL_SECTOR)) return "P2 payload read";
        pos += n;
    }
    if (!assetVerified(data,e->bytes,e->digest)) return "P2 payload SHA-256 mismatch";
    s->loaded[index] = true;
    return NULL;
}
