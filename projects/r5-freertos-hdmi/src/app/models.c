#include "model_store.h"
#include "model_files.h"
#include "rtosprint.h"
#include "ti_drivers_open_close.h"
#include <kernel/dpl/CacheP.h>
#include <kernel/dpl/ClockP.h>
#include <ff_mmcsd.h>
#include <ff_stdio.h>

/* Only the WKUP console task reads MMC1. Each verified asset remains
 * immutable in DDR; the C75 modifies a separate working copy. */
static ModelStore store __attribute__((aligned(128)));
static MMCSD_Handle card;
static FF_Disk_t disk;
static FF_FILE *file;
static bool loaded[SCENE_COUNT][3];
static FF_MMCSD_Config config = {.mediaType=MMCSD_CARD_TYPE_SD,.mmcsdInstance=CONFIG_SD};

static bool readSectors(uint32_t first, uint32_t count, uint8_t *dest)
{
    return ff_fseek(file,first*MODEL_SECTOR,FF_SEEK_SET) == 0 &&
           ff_fread(dest,MODEL_SECTOR,count,file) == count;
}

static const char *mountData(void)
{
    if (!card) card = MMCSD_open(CONFIG_SD,&gMmcsdParams[CONFIG_SD]);
    if (!card || MMCSD_getBlockSize(card) != MODEL_SECTOR) return "MMC1 unavailable";
    /* The SDK numbers primary FAT mounts from zero, in MBR entry order. */
    if (!disk.pxIOManager && !FF_MMCSDDiskInit("/data",&disk,&config,1))
        return "P2 mount failed";
    if (!disk.pxIOManager || !FF_Mounted(disk.pxIOManager)) return "P2 FAT32 unavailable";
    return NULL;
}

static const char *baseCatalog(void)
{
    if (store.mounted) return NULL;
    if (!file) file = ff_fopen("/data/models.bin","rb");
    if (!file) return "missing /data/models.bin";
    uint32_t size = ff_filelength(file);
    if (size%MODEL_SECTOR) return "unaligned models.bin";
    return modelMount(&store,readSectors,size/MODEL_SECTOR);
}

static bool readFile(void *src, uint8_t *dst, uint32_t bytes)
{
    return ff_fread(dst,1,bytes,src) == bytes;
}

static bool loadFile(const ModelFile *asset)
{
    if (asset->address < MODEL_CACHE_BASE || asset->address-MODEL_CACHE_BASE >= MODEL_CACHE_BYTES ||
        asset->bytes > MODEL_CACHE_BYTES-(asset->address-MODEL_CACHE_BASE)) return false;
    FF_FILE *src = ff_fopen(asset->path,"rb");
    if (!src) return false;
    uint8_t *dst = (uint8_t *)(uintptr_t)asset->address;
    bool ok = modelReadFile(readFile,src,ff_filelength(src),dst,asset->bytes,asset->sha);
    ff_fclose(src);
    return ok;
}

bool prepareModel(unsigned scene, bool benchmark)
{
    if (!inferenceScene(scene)) return false;
    unsigned id = modelId(scene);
    bool yolo = id == YOLO;
    unsigned assets[] = {yolo ? MODEL_YOLO_INDEX : MODEL_NET_INDEX,
                         yolo ? MODEL_YOLO_IO_INDEX : MODEL_IO_1_INDEX, MODEL_ELEPHANT_INDEX};
    uint64_t start = ClockP_getTimeUsec();
    const char *error = mountData();
    unsigned bytes = 0;
    if (id >= FACES) {
        const ModelFile *items[] = {&files[id].net,&files[id].io,&files[id].reference};
        for (unsigned i = 0; !error && i < (benchmark ? 3U : 2U); ++i) {
            if (loaded[id][i]) continue;
            if (!loadFile(items[i])) {
                rtosPrintf("@ERROR Missing or invalid %s on P2; check model version\r\n",items[i]->path);
                return false;
            }
            CacheP_wb((void *)(uintptr_t)items[i]->address,items[i]->bytes,CacheP_TYPE_ALLD);
            loaded[id][i] = true;
            bytes += items[i]->bytes;
        }
    } else {
        if (!error) error = baseCatalog();
        for (unsigned i = 0; !error && i < (yolo && benchmark ? 3U : 2U); ++i) {
            unsigned index = assets[i];
            if (!store.loaded[index]) bytes += store.catalog.entries[index].bytes;
            error = modelFetch(&store,readSectors,(uint8_t *)MODEL_CACHE_BASE,index);
        }
    }
    if (error) {
        rtosPrintf("@ERROR Model load: %s; inference request cancelled\r\n",error);
        return false;
    }
    if (id < FACES && bytes) CacheP_wbAll(CacheP_TYPE_ALLD);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (bytes)
        rtosPrintf("@INFO P2: loaded and verified %u bytes in %u us\r\n",
                   bytes,(unsigned)(ClockP_getTimeUsec()-start));
    return true;
}

static const char *where(unsigned id)
{
    if (loaded[id][0] && loaded[id][1]) return "cached";
    const ModelFile *pair[] = {&files[id].net,&files[id].io};
    for (unsigned i = 0; i < 2; ++i) {
        FF_FILE *src = ff_fopen(pair[i]->path,"rb");
        if (!src) return "missing";
        bool ok = ff_filelength(src) == pair[i]->bytes;
        ff_fclose(src);
        if (!ok) return "wrong size";
    }
    return "SD";
}

void reportModels(void)
{
    const char *error = mountData();
    if (error) {
        rtosPrintf("@ERROR Model catalog: %s\r\n",error);
        return;
    }
    const char *base = baseCatalog();
    unsigned cached = 0;
    for (unsigned i = 0; i < MODEL_COUNT; ++i)
        if (store.loaded[i]) cached += store.catalog.entries[i].bytes;
    for (unsigned i = FACES; i < SCENE_COUNT; ++i) {
        if (loaded[i][0]) cached += files[i].net.bytes;
        if (loaded[i][1]) cached += files[i].io.bytes;
        if (loaded[i][2]) cached += files[i].reference.bytes;
    }
    rtosPrintf("@INFO Project data P2:\r\n"
               "-{I} LBA %u, capacity %u MiB, model image %u KiB\r\n"
               "-{%c} Base catalog: %s; DeepLab: %s, YOLOX/tracking: %s, test image: %s\r\n"
               "-{I} Faces: %s, classification: %s, pose: %s, depth: %s, 6D: %s\r\n"
               "-{I} SHA-256 verified in DDR: %u bytes\r\n-COMPLETE\r\n\r\n",
               (unsigned)disk.pxIOManager->xPartition.ulBeginLBA,
               (unsigned)disk.pxIOManager->xPartition.ulTotalSectors/2048,base ? 0 : store.catalog.sectors/2,
               base ? 'W' : 'I',base ? base : "OK",
               base ? "unavailable" : store.loaded[MODEL_NET_INDEX] && store.loaded[MODEL_IO_1_INDEX] ? "cached" : "SD",
               base ? "unavailable" : store.loaded[MODEL_YOLO_INDEX] && store.loaded[MODEL_YOLO_IO_INDEX] ? "cached" : "SD",
               base ? "unavailable" : store.loaded[MODEL_ELEPHANT_INDEX] ? "cached" : "SD",
               where(FACES),where(CLASSIFY),where(POSE),where(DEPTH),where(POSE6D),cached);
}
