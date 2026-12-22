#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "pipeline.h"
#include "uart-rx.h"

static char last[32], output[8192];
static unsigned executed;

void rtosPrintf(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    size_t used = strlen(output);
    int n = vsnprintf(output + used, sizeof(output) - used, format, ap);
    va_end(ap);
    assert(n >= 0 && used+n < sizeof(output));
}

void dispatchCommand(const char *s)
{
    assert(strlen(s) < sizeof(last));
    strcpy(last, s);
    ++executed;
}

static void feed(const char *s)
{
    while (*s) consoleInput(*s++);
}

static void paste(const char *s)
{
    while (*s) consoleReceive(*s++, 0);
}

int main(void)
{
    feed("  bENxh\033[D\177c\033[F   \r\n");
    assert(executed == 1 && !strcmp(last, "bench"));
    feed("xstts\033[H\033[3~\033[C\033[Ca\033[F\r");
    assert(!strcmp(last, "stats"));
    feed("install\003reset\025status\r");
    assert(executed == 3 && !strcmp(last, "status"));
    feed("                                reset\177\033[A\r");
    assert(executed == 3 && strstr(output, "too long"));
    feed("profil\033[A\033[Be\r");
    assert(!strcmp(last, "profile"));
    feed("1\r2\r3\r4\r5\r6\r7\r8\r9\r");
    feed("\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\033[A\r");
    assert(!strcmp(last, "2"));
    /* Cross the ISR ring boundary while processing multiple pasted lines. */
    for (unsigned i = 0; i < 8; ++i) {
        unsigned before = executed;
        paste("sample 64\r\ninflight 12\r\nwrite 1008\r\nbench\r\nstats\r\n");
        consoleDrain();
        assert(executed == before + 5 && !strcmp(last, "stats"));
    }
    unsigned before = executed;
    feed("inst");
    consoleReceive('a', RX_OVERRUN);
    paste("install\r");
    consoleDrain();
    assert(executed == before && strstr(output, "UART overrun"));
    paste("install");
    for (unsigned i = 0; i < 260; ++i) consoleReceive(' ', 0);
    paste("install\r");
    consoleDrain();
    assert(executed == before && strstr(output, "buffer overflow"));
    feed("status\r");
    assert(executed == before + 1 && !strcmp(last, "status"));
    return 0;
}
