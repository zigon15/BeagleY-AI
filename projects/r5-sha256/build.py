#!/usr/bin/env python3
import argparse
import os
import sys
from pathlib import Path

parser = argparse.ArgumentParser(
    description="Build the SRAM-only WKUP R5F SHA-256 test firmware.",
    epilog="Serve with ./netboot.py r5-sha256. Type help at sha256> or reset to return to netboot.",
)
targets = ("sd", "test")
parser.add_argument("target", choices=targets, nargs="?", default="sd")
parser.add_argument("-j", "--jobs", nargs="?", const="", metavar="N")
argv = sys.argv[1:]
for index, arg in enumerate(argv[:-1]):
    if arg in ("-j", "--jobs") and argv[index + 1] in targets:
        argv[index] = "--jobs="
args = parser.parse_args(argv)
if args.jobs and (not args.jobs.isdecimal() or int(args.jobs) < 1):
    parser.error("jobs must be positive")
jobs = [] if args.jobs is None else [f"-j{args.jobs}"]
os.execvp("make", ["make", "-C", str(Path(__file__).resolve().parent), *jobs, args.target])
