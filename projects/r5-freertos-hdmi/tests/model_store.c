#include "model_store.h"
#include "model_files.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *file;
static uint32_t blocks, reads, damaged = UINT32_MAX, fail = UINT32_MAX;
static bool readBlocks(uint32_t first, uint32_t count, uint8_t *dest)
{
    assert(count && count <= 128 && first < blocks && count <= blocks-first);
    ++reads;
    if (first == fail) return false;
    assert(!fseek(file,first*MODEL_SECTOR,SEEK_SET));
    assert(fread(dest,MODEL_SECTOR,count,file) == count);
    if (first == damaged) *dest ^= 1;
    return true;
}

static bool readFile(void *src, uint8_t *dst, uint32_t bytes)
{
    assert(bytes && bytes <= 65536);
    if (fread(dst,1,bytes,src) != bytes) return false;
    if (damaged == 0) dst[0] ^= 1;
    return true;
}

static void testFiles(const char *directory, unsigned end)
{
    for (unsigned id = FACES; id < SCENE_COUNT; ++id) {
        if (id == TRACKING) continue;
        const ModelFile *items[] = {&files[id].net,&files[id].io,&files[id].reference};
        for (unsigned i = 0; i < 3; ++i) {
            const ModelFile *f = items[i];
            assert(f->address >= end && !(f->address%4096));
            assert(f->bytes <= MODEL_CACHE_BASE+MODEL_CACHE_BYTES-f->address);
            end = f->address+f->bytes;
            char path[1024];
            snprintf(path,sizeof(path),"%s/%s",directory,strrchr(f->path,'/')+1);
            FILE *src = fopen(path,"rb");
            uint8_t *dst = malloc(f->bytes);
            assert(src && dst && !fseek(src,0,SEEK_END) && ftell(src) == f->bytes);
            rewind(src);
            assert(!modelReadFile(readFile,src,f->bytes-1,dst,f->bytes,f->sha) && !ftell(src));
            damaged = 0;
            assert(!modelReadFile(readFile,src,f->bytes,dst,f->bytes,f->sha));
            damaged = UINT32_MAX;
            rewind(src);
            assert(modelReadFile(readFile,src,f->bytes,dst,f->bytes,f->sha));
            free(dst);
            fclose(src);
        }
    }
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    file = fopen(argv[1],"rb");
    assert(file && !fseek(file,0,SEEK_END));
    long length = ftell(file);
    assert(length > CATALOG_BYTES && !(length%MODEL_SECTOR));
    blocks = length/MODEL_SECTOR;
    uint8_t *cache = malloc(length);
    assert(cache);
    ModelStore store;
    damaged = 0;
    assert(modelMount(&store,readBlocks,blocks) && !store.mounted);
    damaged = UINT32_MAX;
    assert(modelMount(&store,readBlocks,blocks-1) && !store.mounted);
    assert(!modelMount(&store,readBlocks,blocks));
    assert(modelFetch(&store,readBlocks,cache,MODEL_COUNT));
    assert(store.catalog.entries[MODEL_NET_INDEX].bytes == MODEL_NET_BYTES);
    assert(store.catalog.entries[MODEL_YOLO_INDEX].bytes == MODEL_YOLO_BYTES);
    for (unsigned i = 0; i < MODEL_COUNT; ++i) {
        fail = store.catalog.entries[i].sector;
        assert(modelFetch(&store,readBlocks,cache,i) && !store.loaded[i]);
        damaged = fail;
        fail = UINT32_MAX;
        assert(modelFetch(&store,readBlocks,cache,i) && !store.loaded[i]);
        damaged = UINT32_MAX;
        assert(!modelFetch(&store,readBlocks,cache,i) && store.loaded[i]);
        unsigned before = reads;
        assert(!modelFetch(&store,readBlocks,cache,i) && reads == before);
    }
    free(cache);
    fclose(file);
    testFiles(argv[2],MODEL_CACHE_BASE+length);
    puts("@INFO Model catalog, SHA-256, truncation, read errors and DDR cache passed\r");
}
