#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { LINE_BYTES = 32, HISTORY = 8 };
typedef struct {
    char bytes[LINE_BYTES], draft[LINE_BYTES], history[HISTORY][LINE_BYTES];
    unsigned used, cursor, draftCursor, next, count, depth;
    unsigned escape, parameter;
    bool overflow, cr;
} CommandLine;

enum Input {
    IGNORE, ECHO, ERASE, REDRAW, EMPTY, TOO_LONG, UNKNOWN, HELP, STATUS, CLOCKS,
    MONITOR, RETRY, RESET_BOOT, PROFILE, MODE_MAILBOX, MODE_FIFO, STATS_CMD, BENCH_CMD
};

enum Input commandInput(CommandLine *line, uint8_t ch);
