#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1"]
# ///

import argparse
import os
import sys
from pathlib import Path

import questionary


def main() -> None:
    project = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=f"Build {project.name} and repackage its SD image")
    parser.add_argument("targets", nargs="*", metavar="TARGET",
                        help="sd, ethernet (also builds SD), or netboot-sd (bootloader only)")
    parser.add_argument("--skip-linux", action="store_true", help="reuse this project's last matching kernel build")
    parser.add_argument("-j", "--jobs", nargs="?", const="", metavar="N", help="parallel Make jobs")
    argv = sys.argv[1:]
    # Don't let argparse consume a target as the optional argument to bare -j.
    for index, arg in enumerate(argv[:-1]):
        if arg in ("-j", "--jobs") and argv[index + 1] in ("sd", "ethernet", "netboot-sd"):
            argv[index] = "--jobs="
    args = parser.parse_intermixed_args(argv)
    for target in args.targets:
        if target not in ("sd", "ethernet", "netboot-sd"):
            parser.error(f"unknown target '{target}'; supported: sd, ethernet, netboot-sd")
    if args.jobs and (not args.jobs.isdecimal() or int(args.jobs) < 1):
        parser.error("-j requires a positive number of jobs")

    jobs = [] if args.jobs is None else [f"-j{args.jobs}"]
    if "netboot-sd" in args.targets:
        if args.targets != ["netboot-sd"]:
            parser.error("use netboot-sd alone for a bootloader-only SD image")
        os.execvp("make", ["make", "-C", str(project), *jobs, "netboot-sd"])

    ethernet = "ethernet" in args.targets
    skip_linux = args.skip_linux
    if not args.targets and not skip_linux:
        options = questionary.checkbox(
            f"{project.name}: always build the payload and repackage rootfs and SD.",
            choices=[questionary.Choice("Build the project Linux kernel and modules", value="linux", checked=True),
                     questionary.Choice("Also package Ethernet boot files", value="ethernet")],
        ).unsafe_ask()
        skip_linux = "linux" not in options
        ethernet = "ethernet" in options
    target = "ethernet" if ethernet else "sd"
    os.execvp("make", ["make", "-C", str(project), *jobs, target, f"SKIP_LINUX={int(skip_linux)}"])


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
