#!/usr/bin/env python3
"""Time local firmware restarts on a paired netboot card, not ROM or network time."""

import argparse
import fcntl
import os
import re
import select
import statistics
import termios
import time
import tty
from pathlib import Path


def capture(fd, log, marker, initial=b"", seconds=8):
    stop = time.monotonic() + seconds
    data = bytearray(initial)
    while marker not in data:
        if not select.select([fd], [], [], max(0, stop - time.monotonic()))[0]:
            raise RuntimeError(f"timeout waiting for {marker!r}: {data[-180:]!r}")
        chunk = os.read(fd, 4096)
        if not chunk:
            raise RuntimeError("UART disconnected")
        log.write(chunk)
        data.extend(chunk)
        if b"@ERROR" in data:
            raise RuntimeError(f"firmware error: {data[-240:]!r}")
    return bytes(data)


def benchmark(fd, log, runs):
    results = []
    all_tasks = []
    for i in range(runs + 1):
        # Verify the running application and wake the DSP before each reset.
        os.write(fd, b"v")
        reply = capture(fd, log, b"reply: IRQ\r\n")
        if b"vector sum = 136 " not in reply or b"request: IRQ" not in reply:
            raise RuntimeError("C75 wakeup check failed")
        if i == runs:
            break
        os.write(fd, b"r")
        boot = capture(fd, log, b"@INFO Hardware configuration:")
        header, hardware = boot.split(b"@INFO Hardware configuration:", 1)
        boot = header + capture(fd, log, b"-COMPLETE\r\n\r\n", hardware)
        for marker in (b"----- STARTUP r5-freertos-dsp -----", b"@INFO PASS:", b"MCU R5F: OFF",
                       b"tickless WFI", b"tickless IDLE", b"UART0: 1000000 8N1"):
            if marker not in boot:
                raise RuntimeError(f"missing {marker!r}")
        match = re.search(rb"Project boot to C75 result: (\d+\.\d+) ms", boot)
        tasks = re.search(rb"Project boot to all tasks created: (\d+\.\d+) ms", boot)
        mode = re.search(rb"SD: (\d+) MHz", boot)
        if not match or not mode:
            raise RuntimeError("missing boot timing or SD clock")
        results.append(float(match[1]))
        if tasks:
            all_tasks.append(float(tasks[1]))
            if all_tasks[-1] < results[-1]:
                raise RuntimeError("task creation preceded the startup join")
        path = "ROM handoff" if b"ROM SD handoff and FAT check:" in boot else "full init"
        print(f"-{{I}} Boot {i+1}: {results[-1]:.3f} ms, SD {int(mode[1])} MHz ({path})", flush=True)
    print(f"-{{I}} Min / median / max: {min(results):.3f} / {statistics.median(results):.3f} / "
          f"{max(results):.3f} ms")
    if len(all_tasks) == runs:
        print(f"-{{I}} All tasks created, median: {statistics.median(all_tasks):.3f} ms")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--runs", type=int, default=20)
    args = parser.parse_args()
    if args.runs < 1:
        parser.error("--runs must be positive")
    work = Path(__file__).resolve().parents[2] / "build/r5-freertos-dsp/work"
    work.mkdir(parents=True, exist_ok=True)
    path = work / time.strftime("boots-%Y%m%d-%H%M%S.log")
    print("@INFO SBL clock start to C75 result (warm restarts):", flush=True)
    try:
        with open(args.port, "r+b", buffering=0, opener=lambda p, f: os.open(p, f | os.O_NOCTTY)) as uart:
            fd = uart.fileno()
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            old = termios.tcgetattr(fd)
            try:
                tty.setraw(fd)
                attrs = termios.tcgetattr(fd)
                attrs[2] &= ~(termios.CRTSCTS | termios.CSTOPB)
                attrs[4] = attrs[5] = termios.B1000000
                termios.tcsetattr(fd, termios.TCSAFLUSH, attrs)
                # The USB adapter can still deliver old FIFO contents after
                # tcflush. Discard them until there is a quiet gap.
                quiet_deadline = time.monotonic() + 2
                while select.select([fd], [], [], 0.1)[0]:
                    if time.monotonic() > quiet_deadline:
                        raise RuntimeError("no quiet gap on UART; check firmware and baud rate")
                    if not os.read(fd, 4096):
                        raise RuntimeError("UART disconnected")
                with path.open("xb") as log:
                    print(f"-{{I}} UART log: {path}", flush=True)
                    benchmark(fd, log, args.runs)
            finally:
                termios.tcsetattr(fd, termios.TCSANOW, old)
    except (OSError, RuntimeError) as error:
        print(f"-{{E}} {error}")
        raise SystemExit(1)
    finally:
        print("-COMPLETE\n")


if __name__ == "__main__":
    main()
