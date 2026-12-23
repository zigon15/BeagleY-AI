#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1", "tqdm==4.67.1"]
# ///

import argparse
import os
import sys
from pathlib import Path

parser = argparse.ArgumentParser(
    description="Build the BeagleY-AI Boot Manager development card or Phase 1 ROM diagnostics.",
    formatter_class=argparse.RawDescriptionHelpFormatter,
    epilog="""Use ./setup.py's standalone R5 SDK stage. Select netboot in sudo ./flash.py.

./projects/netboot/build.py sd builds a compact 360 MiB V2 template.
The test target also runs the host UART, interrupt and deployment tests.
Physical order: active P3 Boot Manager at 8 MiB, P1 project at 40 MiB, P2 rootfs at 104 MiB.
Use sudo ./flash.py to expand P2 to the end of the card.
Open ./uart.sh at 1000000 8N1 (3.3 V, 3-pin JST debug connector).
Boot Manager: press a key within 3s or let the automatic network update start.
  Enter (or b)  Verify and boot the installed project without using Ethernet.
  n             Check for a network update now.
  l             Install and boot Recovery Firmware from protected SD storage.
  r (or a)      Restart Boot Manager.
  d             Performance diagnostics and SD mode selection.
  c             Open the net> CLI with DDR and pipeline controls.
Diagnostics: 1 authenticated RX, 2 SHA-256, 3 HMAC, 4 SD read sweep,
5 last timings, 6 authenticated RX without cycle profiling, s retest SRAM,
p PIO/ADMA2, h toggle 25 MHz/auto, m return.
a toggles SA3UL versus software for this boot. Network updates automatically
test one-packet hashing and streaming. Files from 8 KiB up to (but excluding)
4 MiB use one DDR packet. Larger files stream through two uncached 4 MiB DDR buffers.
At net>, benchverify compares two read-only passes over the beginning of P2.
Use sample to select 8, 64, 256 or 1024 MiB. The mbedTLS reference runs first
and is excluded from the reported verification rate.
v manually retests streaming and limits it to files below 4 GiB for this boot.
V also checks a 4 GiB + 128 KiB vector and enables larger files on success.
Cached boots and local recovery always use software verification.
w then y writes 16 MiB in 128 KiB calls, looping over the reserved 1 MiB
at offset 7 MiB before P3. Only blank or known test data is accepted. Timing
excludes preflight and final readback. Small-area writes can be cached.
Every Boot Manager start validates two fixed 128 KiB MCU SRAM buffers.
An SRAM test failure halts the manager before any SD writes.
MMC1 tries SDR104 (200 MHz), SDR50 (100 MHz), 50 MHz and 25 MHz.
Reads are checked against a 25 MHz baseline before enabling writes.
Use ./netboot.py base-linux --stats with 1 and 6 to compare RX rates.
Installations report per-file SD throughput over successful write calls,
including sector padding and concurrent DMA work, excluding fetch and readback.
DDR transfers use v5 grouped credits and v4 selective retransmissions.
Both use 64-bit byte offsets and sizes for all artifacts. Each
chunk is authenticated before writing and the whole file on readback.
Older cards require a one-time reflash with the new Boot Manager.
Returning from Recovery Firmware can reuse the previous Linux filesystems.
Use --force to reinstall the original filesystem seed and discard runtime changes.
Run ./netboot.py netboot for Test Firmware or netboot-alt for Recovery Firmware.
In either firmware: m (or a) returns to Boot Manager; r restarts the firmware.
Keep build/netboot/work/netboot.key paired with this card across cleans.

Phase 1: ./projects/netboot/build.py phase1 builds four standalone ROM probes.
Use sudo ./flash.py --phase1 CASE on a test SD, then ./uart.sh and power on:
  p3       P3 active, both FATs populated: expect A. Press b for raw B,
           then r for another B without touching DEVSTAT. Power cycle for A.
  p1       Identical except P1 active: expect C.
  empty    P3 active, P1 formatted but empty: expect A.
  damaged  P3 active, P1 FAT32 boot records erased: expect A.""",
)
targets = ("sd", "phase1", "test")
parser.add_argument("target", choices=targets, nargs="?", default="sd")
parser.add_argument("--small-sha", action="store_true", help="build the size-optimized SHA-256 baseline")
parser.add_argument("-j", "--jobs", nargs="?", const="", metavar="N", help="parallel Make jobs")
argv = sys.argv[1:]
for index, arg in enumerate(argv[:-1]):
    if arg in ("-j", "--jobs") and argv[index + 1] in targets:
        argv[index] = "--jobs="
args = parser.parse_args(argv)
if args.jobs and (not args.jobs.isdecimal() or int(args.jobs) < 1):
    parser.error("-j requires a positive number of jobs")
jobs = [] if args.jobs is None else [f"-j{args.jobs}"]
os.execvp("make", ["make", "-C", str(Path(__file__).resolve().parent), *jobs,
                  "SHA_MODE=" + ("small" if args.small_sha else "fast"), args.target])
