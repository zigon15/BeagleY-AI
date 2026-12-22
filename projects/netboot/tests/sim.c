#include "sim.h"
#include "pipeline.h"
#include <string.h>
#include <time.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_t workers[3];
static _Thread_local unsigned notification;
static unsigned started;
static bool stopping;
void cpuSample(bool start) {}
void enterCritical(void) { pthread_mutex_lock(&lock); }
void exitCritical(void) { pthread_mutex_unlock(&lock); }

static void release(void)
{
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

static void wait(void)
{
    if (!stopping) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 10;
        assert(!pthread_cond_timedwait(&changed, &lock, &until));
    }
    if (stopping) {
        pthread_mutex_unlock(&lock);
        pthread_exit(NULL);
    }
}

TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &notification; }
void xTaskNotifyGive(TaskHandle_t task)
{
    pthread_mutex_lock(&lock);
    ++*task;
    release();
}

void ulTaskNotifyTake(int clear, unsigned timeout)
{
    pthread_mutex_lock(&lock);
    while (!notification) wait();
    notification = 0;
    release();
}

QueueHandle_t xQueueCreateStatic(unsigned size, unsigned item, uint8_t *buffer, StaticQueue_t *q)
{
    assert(item == sizeof(void *));
    *q = (StaticQueue_t){.size = size, .entries = (void **)buffer};
    return q;
}

int xQueueSend(QueueHandle_t q, const void *item, unsigned timeout)
{
    pthread_mutex_lock(&lock);
    while (q->used == q->size) wait();
    memcpy(&q->entries[(q->head + q->used++) % q->size], item, sizeof(void *));
    release();
    return pdPASS;
}

int xQueueReceive(QueueHandle_t q, void *item, unsigned timeout)
{
    pthread_mutex_lock(&lock);
    if (!timeout && !q->used) {
        release();
        return 0;
    }
    while (!q->used) wait();
    memcpy(item, &q->entries[q->head], sizeof(void *));
    q->head = (q->head + 1) % q->size;
    --q->used;
    release();
    return pdPASS;
}

unsigned uxQueueMessagesWaiting(QueueHandle_t q)
{
    pthread_mutex_lock(&lock);
    unsigned count = q->used;
    pthread_mutex_unlock(&lock);
    return count;
}

void pipeline_register(unsigned source)
{
    pthread_mutex_lock(&lock);
    ++started;
    release();
}

static void *run(void *arg)
{
    void (*tasks[])(void *) = {rxTask, hashTask, sdTask};
    tasks[(uintptr_t)arg](NULL);
    return NULL;
}

void pipeline_open(void)
{
    stats = (PipelineStats){0};
    started = 0;
    stopping = false;
    pipeline_init();
    for (uintptr_t i = 0; i < 3; ++i)
        assert(!pthread_create(&workers[i], NULL, run, (void *)i));
    pthread_mutex_lock(&lock);
    while (started < 3) wait();
    release();
}

void pipeline_close(void)
{
    pthread_mutex_lock(&lock);
    stopping = true;
    release();
    for (unsigned i = 0; i < 3; ++i)
        assert(!pthread_join(workers[i], NULL));
}
