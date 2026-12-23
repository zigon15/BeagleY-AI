#include "pipeline.h"
#include "uart-rx.h"

void dispatchCommand(const char *s);

#ifdef NETBOOT_RX_LAB
#include "lab.h"
#else
#define R5_PROMPT "net> "
#endif
#define print rtosPrintf
#define executeCommand dispatchCommand
#define consoleInput editLine
#include "r5-line.inc"
#undef consoleInput

static bool discard;

void consoleFault(unsigned fault)
{
    discard = true;
    rtosPrintf("\r\n@WARN UART %s; line discarded, press Enter\r\n",
               fault & RX_OVERRUN ? "overrun" : fault & RX_OVERFLOW ? "buffer overflow" : "line error");
}

void consoleInput(uint8_t ch)
{
    if (discard) {
        if (ch != '\r' && ch != '\n' && ch != 3) return;
        discard = false;
        ch = 3; /* Cancel both the queued suffix and any text already edited. */
    }
    editLine(ch);
}
