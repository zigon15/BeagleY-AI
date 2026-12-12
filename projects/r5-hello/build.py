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
    parser.add_argument("target", nargs="?", choices=["sd"], help="build SD without prompting")
    parser.add_argument("--skip-linux", action="store_true", help="reuse this project's last matching kernel build")
    parser.add_argument("-j", "--jobs", nargs="?", const="", metavar="N", help="parallel Make jobs")
    argv = sys.argv[1:]
    # Don't let argparse consume a target as the optional argument to bare -j.
    for index, arg in enumerate(argv[:-1]):
        if arg in ("-j", "--jobs") and argv[index + 1] == "sd":
            argv[index] = "--jobs="
    args = parser.parse_args(argv)
    if args.jobs and (not args.jobs.isdecimal() or int(args.jobs) < 1):
        parser.error("-j requires a positive number of jobs")

    skip_linux = args.skip_linux
    if args.target is None and not skip_linux:
        skip_linux = not questionary.confirm(
            f"{project.name}: build the Linux kernel and modules before packaging SD?", default=True
        ).unsafe_ask()
    jobs = [] if args.jobs is None else [f"-j{args.jobs}"]
    os.execvp("make", ["make", "-C", str(project), *jobs, "sd", f"SKIP_LINUX={int(skip_linux)}"])


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
