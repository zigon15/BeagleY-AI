/* MAIN_UART0 line editing, following the HDMI console's key bindings. */
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

enum { HISTORY = 8, R5_LINE_BYTES = 32 };
static char line[R5_LINE_BYTES], draft[R5_LINE_BYTES], history[HISTORY][R5_LINE_BYTES];
static unsigned used, cursor, saved, next, count, depth, escape, parameter;
static bool overflow, cr;

static void redraw(void)
{
    print("\r" R5_PROMPT "%s\033[K", line);
    if (cursor < used)
        print("\033[%uD", used - cursor);
}

static void submit(void)
{
    char *s = line;
    while (*s == ' ') ++s;
    size_t n = strlen(s);
    while (n && s[n-1] == ' ') s[--n] = 0;
    if (!n)
        return;
    for (unsigned i = 0; i < n; ++i)
        if (s[i] >= 'A' && s[i] <= 'Z')
            s[i] += 'a' - 'A';
    if (!count || strcmp(history[(next + HISTORY - 1) % HISTORY], s)) {
        strcpy(history[next], s);
        next = (next + 1) % HISTORY;
        if (count < HISTORY) ++count;
    }
    executeCommand(s);
}

static void special(uint8_t ch)
{
    if (escape == 1) {
        escape = ch == '[' || ch == 'O' ? 2 : 0;
        parameter = 0;
        return;
    }
    if (ch < 0x40) {
        parameter = ch >= '0' && ch <= '9' && parameter < 10 ?
                    parameter * 10 + ch - '0' : 100;
        return;
    }
    escape = 0;
    if (ch == '~') {
        if (parameter == 1 || parameter == 7) ch = 'H';
        else if (parameter == 4 || parameter == 8) ch = 'F';
        else if (parameter == 3 && cursor < used) {
            memmove(line + cursor, line + cursor + 1, used - cursor);
            --used;
            redraw();
            return;
        } else return;
    } else if (parameter > 1) return;
    switch (ch) {
    case 'A':
    case 'B':
        if (ch == 'A') {
            if (depth == count) return;
            if (!depth) {
                strcpy(draft, line);
                saved = cursor;
            }
            ++depth;
        } else {
            if (!depth) return;
            --depth;
        }
        strcpy(line, depth ? history[(next + HISTORY - depth) % HISTORY] : draft);
        used = strlen(line);
        cursor = depth ? used : saved;
        break;
    case 'C': if (cursor < used) ++cursor; break;
    case 'D': if (cursor) --cursor; break;
    case 'H': cursor = 0; break;
    case 'F': cursor = used; break;
    default: return;
    }
    redraw();
}

void consoleInput(uint8_t ch)
{
    bool skip = cr && ch == '\n';
    cr = ch == '\r';
    if (skip) return;
    if (cr || ch == '\n' || ch == 3 || ch == 21) {
        if (ch != 21) {
            print("\r\n");
            if (ch != 3) {
                if (overflow) print("@WARN Command too long\r\n");
                else submit();
            }
            print(R5_PROMPT);
        }
        line[0] = 0;
        used = cursor = escape = depth = 0;
        overflow = false;
        if (ch == 21) redraw();
        return;
    }
    if (overflow) return;
    if (ch == 27) {
        escape = 1;
    } else if (escape) {
        special(ch);
    } else if (ch == '\b' || ch == 127) {
        if (!cursor) return;
        memmove(line + cursor - 1, line + cursor, used - cursor + 1);
        --cursor;
        --used;
        if (cursor == used) print("\b \b");
        else redraw();
    } else if (ch >= 32 && ch <= 126) {
        if (used == R5_LINE_BYTES - 1) {
            overflow = true;
            return;
        }
        memmove(line + cursor + 1, line + cursor, used - cursor + 1);
        line[cursor++] = ch;
        ++used;
        if (cursor == used) print("%c", ch);
        else redraw();
    }
}
