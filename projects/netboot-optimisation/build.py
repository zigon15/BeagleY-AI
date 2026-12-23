#!/usr/bin/env python3
import argparse
import os
from pathlib import Path

parser = argparse.ArgumentParser(
    description="Build the read-only WKUP R5F netboot RX benchmark.",
    epilog="Deploy via ./netboot.py netboot-optimisation. Start this project's serve.py, "
           "then use bench for throughput or profile for RX cycle counts. reset returns to the Boot Manager.",
)
parser.add_argument("target", nargs="?", choices=("sd", "test"), default="sd")
parser.add_argument("-j", "--jobs", type=int, default=4)
args = parser.parse_args()
if args.jobs < 1:
    parser.error("jobs must be positive")
os.execvp("make", ["make", "-C", str(Path(__file__).resolve().parent), f"-j{args.jobs}", args.target])
