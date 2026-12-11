#include <stddef.h>
#include <stdint.h>

static volatile char trace[128] __attribute__((section(".trace")));

/* Linux remoteproc ABI: one RSC_TRACE entry, exposed as trace0 in debugfs. */
struct resource_table {
    uint32_t version, count, reserved[2], offsets[1];
    struct {
        uint32_t type, address, length, reserved;
        char name[32];
    } trace;
};

__attribute__((used, section(".resource_table")))
static const struct resource_table resources = {
    .version = 1,
    .count = 1,
    .offsets = { offsetof(struct resource_table, trace) },
    .trace = {
        .type = 2,
        .address = (uint32_t)trace,
        .length = sizeof(trace),
        .name = "mcu-r5-hello",
    },
};

void r5_main(void)
{
    static const char greeting[] = "Hello from the BeagleY-AI MCU R5F core!\n";
    for (size_t i = 0; i < sizeof(greeting); ++i)
        trace[i] = greeting[i];
    __asm__ volatile ("dsb sy" ::: "memory");
}
