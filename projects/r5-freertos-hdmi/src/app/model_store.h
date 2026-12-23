#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "model_layout.h"
#include "asset.h"

/* All offsets are relative to the start of models.bin. */
enum { MODEL_SECTOR = 512, CATALOG_BYTES = 4096 };
typedef struct {
    char name[24];
    uint32_t sector, bytes;
    uint8_t digest[32];
} ModelEntry;
typedef struct {
    char magic[8];
    uint32_t sectors, count;
    ModelEntry entries[MODEL_COUNT];
    uint8_t padding[CATALOG_BYTES-16-MODEL_COUNT*64];
} ModelCatalog;
_Static_assert(sizeof(ModelEntry) == 64 && sizeof(ModelCatalog) == CATALOG_BYTES, "P2 catalog ABI");

typedef bool (*ModelRead)(uint32_t sector, uint32_t count, uint8_t *dest);
typedef struct {
    ModelCatalog catalog;
    bool mounted;
    bool loaded[MODEL_COUNT];
} ModelStore;

const char *modelMount(ModelStore *store, ModelRead read, uint32_t capacity);
const char *modelFetch(ModelStore *store, ModelRead read, uint8_t *cache, unsigned index);
bool modelReadFile(FileRead read, void *file, uint32_t length, uint8_t *dst,
                   uint32_t expected, const uint8_t sha[32]);
bool prepareModel(unsigned scene, bool benchmark);
void reportModels(void);
