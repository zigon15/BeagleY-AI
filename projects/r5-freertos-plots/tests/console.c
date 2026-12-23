#include "sample.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static char result[32];
static void executeCommand(const char *s) { strcpy(result,s); }
#define print(...) ((void)0)
#include "r5-line.inc"
static void keys(const char *s) { while (*s) consoleInput(*s++); }
int main(void)
{
    keys("STTUS\033[D\033[D\033[Da\r");
    assert(!strcmp(result,"status"));
    keys("monitor\r\033[A\033[A\r");
    assert(!strcmp(result,"status"));
    keys("reset                                 \r");
    assert(!strcmp(result,"status"));
    keys("abc\025help\r");
    assert(!strcmp(result,"help"));
    puts("@INFO " SAMPLE_TITLE " console editing, history and overflow passed\r");
}
