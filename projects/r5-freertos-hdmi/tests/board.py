#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["pyserial==3.5"]
# ///
"""Exercise already-installed HDMI firmware over MAIN_UART0; never writes SD."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import re
import signal
import time

import serial


SCENES = ("segmentation", "yolo", "tracking", "faces", "classify", "pose", "depth", "pose6d")
PROMPT = b"hdmi> "


def command(port, log, text, expect=None, timeout=20):
    # Pace the FTDI bridge by console echo. The CLI is deliberately lower
    # priority than plotting; a whole USB packet can overrun a one-byte RX.
    for ch in text.encode("ascii"):
        port.write(bytes([ch]))
        echo = port.read(1)
        if not echo:
            echo = port.read(1)
        if echo != bytes([ch]):
            port.write(b"\x03")
            raise RuntimeError(f"{text}: unexpected echo {echo!r} for {chr(ch)!r}")
    port.write(b"\r")
    end = time.monotonic() + timeout
    data = bytearray(text.encode("ascii"))
    while not data.endswith(PROMPT) and time.monotonic() < end:
        data.extend(port.read(port.in_waiting or 1))
    log.write(data)
    log.flush()
    reply = data.decode(errors="replace")
    if (not data.endswith(PROMPT) or "@ERROR" in reply or "@WARN" in reply or
            "-{E}" in reply or (expect and not re.search(expect, reply))):
        raise RuntimeError(f"{text}: {reply[-1400:]}")
    return reply


@contextmanager
def dashboard(port, log):
    """Keep a cancelled test from leaving a frozen or hidden result."""
    try:
        yield
    finally:
        # Cancel a partially typed command and wait for the CLI to be ready.
        port.write(b"\x03")
        previous = port.timeout
        port.timeout = 20
        ready = port.read_until(PROMPT).endswith(PROMPT)
        port.timeout = previous
        if ready:
            for text in ("ai overlay on", "ai resume", "ai fullscreen off",
                         "display direct off", "ai line 50", "mode fifo"):
                command(port, log, text)


def exercise(port, log, duration, scenes):
    def run(text, expect=None):
        return command(port, log, text, expect)

    def scanout():
        text = run("display planes", "2 active planes")
        match = re.search(r"single-frame reversals (\d+) (\d+) (\d+) (\d+)", text)
        if not match:
            raise RuntimeError("DSS signature reporting unavailable")
        return match.groups()

    run("status", "running, pixel clock 148500000 Hz")
    run("ai models", "Base catalog: OK")
    cycle = scenes == SCENES
    if cycle:
        run("ai stop")
        run("camera stop")
        run("ai fullscreen off")
        run("mode fifo")
        run("dma mode auto")
        run("dma status", "BCDMA0 available")
        run("dma bench", "8294400 bytes: CPU [0-9]+, DMA [0-9]+")
        run("demo plots")
        run("bench", "First to last presentation: 60.0 fps")
        run("display direct on")
    start = time.monotonic()
    iteration = 0
    while True:
        for scene in scenes:
            if cycle or not iteration:
                run("demo " + scene, "initialization [0-9]+ us")
            run("ai bench", "matches 10/10")
            run("ai stats")
            # These four regions cover static labels only on the DeepLab
            # dashboard. Ignore transitions into the scene and fullscreen.
            before = scanout() if scene == "segmentation" else None
            profile = run("ai profile", r"12[0-9] result intervals.*HDMI underflows 0")
            if before and before != scanout():
                raise RuntimeError("DeepLab: one-frame change in a static DSS output region")
            run("status", r"VID/VIDL1 underruns 0/0, sync lost 0,")
            row = next(line for line in profile.splitlines() if "result intervals" in line)
            print(f"{time.monotonic()-start:6.1f}s {scene:13s} {row}", flush=True)
            if scene in ("segmentation", "pose", "pose6d"):
                run("ai alignment", r"paired presentations [1-9][0-9]*, mismatches 0\b")
            if not cycle:
                run("dma stats", "faults 0")
                run("camera status", r"overflows 0, CRC 0, ECC 0, VISS errors 0x0")
                continue
            if scene == "tracking":
                run("ai line 45")
            if scene == "faces":
                run("ai pixelate on")
                run("ai pixelate off")
            if scene == "depth":
                run("ai palette gray")
                run("ai contours on")
                run("ai contours off")
                run("ai palette color")
            if scene != "segmentation":
                run("ai freeze")
                run("ai overlay off")
                run("ai fullscreen on")
                run("profile", "underflows 0")
                run("display planes", "1 active planes")
                run("ai overlay on")
                run("ai resume")
                run("ai fullscreen off")
            run("dma stats", "faults 0")
            run("camera status", r"overflows 0, CRC 0, ECC 0, VISS errors 0x0")
        if run("monitor").count("RTOS monitor:") != 3:
            raise RuntimeError("missing task snapshot")
        run("memory pools")
        if cycle:
            run("mode mailbox" if iteration % 2 == 0 else "mode fifo")
        iteration += 1
        if time.monotonic()-start >= duration:
            break
    print(f"Passed {iteration} cycles in {time.monotonic()-start:.1f}s", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--seconds", type=int, default=0)
    selection = parser.add_mutually_exclusive_group(required=True)
    selection.add_argument("--scene", choices=SCENES, help="test one dashboard without cycling")
    selection.add_argument("--cycle", action="store_true", help="cycle demos and exercise fullscreen controls")
    args = parser.parse_args()
    work = Path(__file__).resolve().parents[3]/"build/r5-freertos-hdmi/work"
    work.mkdir(parents=True, exist_ok=True)
    with serial.Serial(args.port, 1000000, timeout=0.05, exclusive=True) as uart, \
            (work/"regression-uart.log").open("ab") as output:
        if args.cycle:
            signal.signal(signal.SIGTERM, signal.default_int_handler)
            with dashboard(uart, output):
                exercise(uart, output, args.seconds, SCENES)
        else:
            exercise(uart, output, args.seconds, (args.scene,))
