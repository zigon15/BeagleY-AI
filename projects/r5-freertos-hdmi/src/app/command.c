#include <string.h>
#include "command.h"

static enum Input parse(CommandLine *line)
{
    char *s = line->bytes;
    while (*s == ' ') ++s;
    size_t n = strlen(s);
    while (n && s[n-1] == ' ') s[--n] = '\0';
    if (!n) return EMPTY;
    for (size_t i = 0; i < n; ++i)
        if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 'a'-'A';
    if (!line->count || strcmp(line->history[(line->next+HISTORY-1)%HISTORY],s)) {
        strcpy(line->history[line->next],s);
        line->next = (line->next+1)%HISTORY;
        if (line->count < HISTORY) ++line->count;
    }
    if (!strcmp(s,"help") || !strcmp(s,"?")) return HELP;
    if (!strcmp(s,"status")) return STATUS;
    if (!strcmp(s,"clocks")) return CLOCKS;
    if (!strcmp(s,"monitor") || !strcmp(s,"tasks")) return MONITOR;
    if (!strcmp(s,"retry")) return RETRY;
    if (!strcmp(s,"reset")) return RESET_BOOT;
    if (!strcmp(s,"profile")) return PROFILE;
    if (!strcmp(s,"stats")) return STATS_CMD;
    if (!strcmp(s,"bench") || !strcmp(s,"bench cached")) return BENCH_CMD;
    if (!strcmp(s,"mode mailbox")) return MODE_MAILBOX;
    if (!strcmp(s,"mode fifo")) return MODE_FIFO;
    return UNKNOWN;
}

static enum Input recall(CommandLine *line, bool older)
{
    if (older) {
        if (line->depth == line->count) return IGNORE;
        if (!line->depth) {
            strcpy(line->draft,line->bytes);
            line->draftCursor = line->cursor;
        }
        ++line->depth;
    } else {
        if (!line->depth) return IGNORE;
        --line->depth;
    }
    unsigned pos = (line->next+HISTORY-line->depth)%HISTORY;
    strcpy(line->bytes,line->depth ? line->history[pos] : line->draft);
    line->used = strlen(line->bytes);
    line->cursor = line->depth ? line->used : line->draftCursor;
    return REDRAW;
}

static enum Input escapeKey(CommandLine *line, uint8_t ch)
{
    if (line->escape == 1) {
        line->escape = (ch == '[' || ch == 'O') ? 2 : 0;
        line->parameter = 0;
        return IGNORE;
    }
    /* Consume the entire CSI, including unsupported modifier sequences. */
    if (ch < 0x40) {
        if (ch >= '0' && ch <= '9' && line->parameter < 10)
            line->parameter = line->parameter*10 + ch-'0';
        else
            line->parameter = 100;
        return IGNORE;
    }
    line->escape = 0;
    unsigned p = line->parameter;
    if (ch == '~') {
        if (p == 1 || p == 7) ch = 'H';
        else if (p == 4 || p == 8) ch = 'F';
        else if (p == 3 && line->cursor < line->used) {
            memmove(line->bytes+line->cursor,line->bytes+line->cursor+1,line->used-line->cursor);
            --line->used;
            return REDRAW;
        } else return IGNORE;
    } else if (p > 1) return IGNORE;
    switch (ch) {
    case 'A': return recall(line,true);
    case 'B': return recall(line,false);
    case 'C': if (line->cursor < line->used) ++line->cursor; break;
    case 'D': if (line->cursor) --line->cursor; break;
    case 'H': line->cursor = 0; break;
    case 'F': line->cursor = line->used; break;
    default: return IGNORE;
    }
    return REDRAW;
}

enum Input commandInput(CommandLine *line, uint8_t ch)
{
    bool crlf = line->cr && ch == '\n';
    line->cr = ch == '\r';
    if (crlf) return IGNORE;
    if (ch == '\r' || ch == '\n' || ch == 3 || ch == 21) {
        enum Input result = ch == 21 ? REDRAW : ch == 3 ? EMPTY : line->overflow ? TOO_LONG : parse(line);
        line->used = line->cursor = line->escape = line->depth = 0;
        line->bytes[0] = '\0';
        line->overflow = false;
        return result;
    }
    /* Discard the entire overlong line, including any command suffix. */
    if (line->overflow) return IGNORE;
    if (ch == 27) {
        line->escape = 1;
        return IGNORE;
    }
    if (line->escape) return escapeKey(line,ch);
    if (ch == '\b' || ch == 127) {
        if (!line->cursor) return IGNORE;
        memmove(line->bytes+line->cursor-1,line->bytes+line->cursor,line->used-line->cursor+1);
        --line->cursor;
        --line->used;
        return line->cursor == line->used ? ERASE : REDRAW;
    }
    if (ch < 32 || ch > 126) return IGNORE;
    if (line->used == sizeof(line->bytes)-1) {
        line->overflow = true;
        return IGNORE;
    }
    memmove(line->bytes+line->cursor+1,line->bytes+line->cursor,line->used-line->cursor+1);
    line->bytes[line->cursor++] = ch;
    ++line->used;
    return line->cursor == line->used ? ECHO : REDRAW;
}
