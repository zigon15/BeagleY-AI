#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///

import argparse
import os
import sys
from pathlib import Path

parser = argparse.ArgumentParser(description="Build FreeRTOS + DSP firmware and repackage the standalone SD image.")
parser.add_argument("target", choices=["sd"], nargs="?", default="sd")
parser.add_argument("--sd-mhz", type=int, choices=(25, 50, 100, 200),
                    help="force full SD initialization with this clock ceiling (default: reuse ROM, then up to 200 MHz on fallback)")
parser.add_argument("-j", "--jobs", nargs="?", const="", metavar="N", help="parallel Make jobs")
argv = sys.argv[1:]
for index, arg in enumerate(argv[:-1]):
    if arg in ("-j", "--jobs") and argv[index + 1] == "sd":
        argv[index] = "--jobs="
args = parser.parse_args(argv)
if args.jobs and (not args.jobs.isdecimal() or int(args.jobs) < 1):
    parser.error("-j requires a positive number of jobs")
jobs = [] if args.jobs is None else [f"-j{args.jobs}"]
speed = [f"SD_MHZ={args.sd_mhz}"] if args.sd_mhz else []
os.execvp("make", ["make", "-C", str(Path(__file__).resolve().parent), *jobs, *speed, "sd"])
