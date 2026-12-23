#include <kernel/nortos/dpl/common/printf.h>
#include "menu.h"
#include "progress.h"

void showBootMenu(const char *installed, bool automatic)
{
    char text[384];
    snprintf(text, sizeof(text),
             "BeagleY-AI Boot Manager\r\n\r\n"
             "Installed: %s\r\n\r\n"
             "  [Enter] Boot installed project now\r\n"
             "  [n]     Network update\r\n"
             "  [l]     Install local recovery\r\n"
             "  [d]     Performance diagnostics\r\n"
             "  [c]     Interactive console\r\n"
             "  [r]     Restart Boot Manager\r\n%s",
             installed, automatic ? "\r\nAutomatic network update in 3s...\r\n" : "");
    progress_write(text);
}

void showDiagnostics(void)
{
    progress_write("Performance diagnostics\r\n\r\n"
                   "  [1]  Authenticated RX with profiling\r\n"
                   "  [2]  SHA-256 benchmark\r\n"
                   "  [3]  HMAC benchmark\r\n"
                   "  [4]  SD read benchmark\r\n"
                   "  [5]  Last transfer timings\r\n"
                   "  [6]  RX without profiling\r\n\r\n"
                   "  [a]  Toggle hardware SHA-256\r\n"
                   "  [p]  Toggle ADMA2 / PIO\r\n"
                   "  [h]  Toggle SD speed: auto / 25 MHz\r\n"
                   "  [s]  Retest MCU SRAM\r\n"
                   "  [w]  SD scratch write benchmark (requires confirmation)\r\n"
                   "  [v]  Validate SHA-256 streaming\r\n"
                   "  [V]  Validate SHA-256 streaming above 4 GiB\r\n\r\n"
                   "  [m]  Return to Boot Manager\r\n");
}

void showCommands(void)
{
    progress_write("Boot Manager commands\r\n\r\n"
                   "  status       Card and pipeline state\r\n"
                   "  memory, ddr  DDR configuration\r\n"
                   "  monitor      WKUP task snapshot\r\n"
                   "  profile      Last transfer timings\r\n"
                   "  stats        Pipeline and interrupt counters\r\n\r\n"
                   "  bench        Authenticated receive only\r\n"
                   "  benchddr     DDR throughput\r\n"
                   "  benchsha     Hardware SHA-256 throughput\r\n"
                   "  benchverify  Read-only SD verification against mbedTLS\r\n"
                   "  benchwrite   SD scratch write test\r\n"
                   "  benchsd      Write, verify and restore up to 1 MiB of SD scratch\r\n"
                   "  benchloop    Cycle sample over SD scratch; verify final contents\r\n\r\n"
                   "  sample       RX or verification size: 8, 64, 256 or 1024 MiB\r\n"
                   "  inflight     Window limit: 1..64, capped by RX ring\r\n"
                   "  write        Target KiB: 1..1024, whole windows\r\n"
                   "  burst        Toggle 32/16 packets per request\r\n"
                   "  stream       Toggle v5 credits / v4 requests\r\n"
                   "  irq          Toggle interrupt waits / polling\r\n"
                   "  sha          Toggle SA3UL / software\r\n\r\n"
                   "  install      Replace project from paired host\r\n"
                   "  recover      Install local recovery\r\n"
                   "  boot         Verify and boot project\r\n"
                   "  reset        Return to P3\r\n"
                   "  help, ?      Show commands\r\n\r\n"
                   "Up/Down history, Left/Right, Home/End, Backspace/Delete\r\n"
                   "Ctrl+U clear, Ctrl+C cancel\r\n\r\n");
}
