#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1", "tqdm==4.67.1"]
# ///
"""Serve SD updates to the paired BeagleY-AI Boot Manager."""

import argparse
import fcntl
import ipaddress
import json
import os
import subprocess
import sys
import threading
from contextlib import contextmanager
from pathlib import Path

import questionary
from tqdm import tqdm

from projects.netboot import deploy

ROOT = Path(__file__).resolve().parent


@contextmanager
def build_lock(project: Path, *, wait=True):
    """Serialize cache publication with other converters, builds and cleans."""
    fd = os.open(project, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | (0 if wait else fcntl.LOCK_NB))
        yield
    finally:
        os.close(fd)


def build_stamp(source: Path):
    """Detect repacks and in-place repairs without hashing an idle SD image."""
    if source.name == "sd.img":
        paths = [source.with_name("build-info.txt"), source]
    else:
        paths = [source / "build-info.txt", source / deploy.DATA_FILE, source / deploy.P4_FILE,
                 *(source / name for name, _, _ in deploy.SLOTS)]
    stamp = []
    for path in paths:
        try:
            st = path.stat()
        except FileNotFoundError:
            stamp.append(None)
        else:
            stamp.append((st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns))
    return source, stamp


@contextmanager
def watch_build(name, project, key, args):
    """Publish verified responders without blocking UDP while a project builds or converts."""
    current = stamp = None
    stop = threading.Event()

    def refresh():
        nonlocal current, stamp
        with build_lock(project, wait=current is None):
            source = deploy.bundle_source(ROOT, name)
            revision = build_stamp(source) if source is not None else None
            if current is not None and revision == stamp:
                return
            # Record failed attempts too. Retry when the build is replaced or repaired.
            stamp = revision
            if source is None:
                raise ValueError(f"No compatible build for {name}")
            desc, parts = deploy.snapshot(name, source)

        candidate = deploy.Responder(key, desc, parts, args.force, args.window, args.block_size,
                                      getattr(args, "inflight_kib", 0))
        if len(parts) == 6 and (current is None or current.build != candidate.build):
            tqdm.write(f"@WARN {name} supplies a custom partition layout. Installing can replace P1, P2 and P4.")
        elif deploy.uses_data(parts) and (current is None or current.build != candidate.build):
            tqdm.write(f"@WARN {name} owns P2. Installing its data.img replaces any Linux filesystem there.")
        if current is None:
            current = candidate
        elif candidate.build != current.build:
            current = candidate
            tqdm.write(f"@INFO Reloaded {deploy.display_name(name)} {current.build.hex()} for new transfers.")

    def watch():
        while not stop.wait(0.5):
            try:
                refresh()
            except BlockingIOError:
                continue  # A build or clean still holds the project lock.
            except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
                tqdm.write(f"@WARN Cannot reload {name}: {error}. Keeping {current.build.hex()}.")

    refresh()
    worker = threading.Thread(target=watch, name="netboot-reload")
    worker.start()
    try:
        yield lambda: current
    finally:
        stop.set()
        worker.join()


def local_network(host: str) -> ipaddress.IPv4Network:
    links = json.loads(subprocess.check_output(["ip", "-j", "-4", "address", "show"]))
    for link in links:
        for addr in link["addr_info"]:
            if addr["local"] == host:
                return ipaddress.IPv4Network((host, addr["prefixlen"]), strict=False)
    raise RuntimeError(f"This host does not own {host}. Check its Wi-Fi connection and router DHCP reservation.")


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="""Build a project normally with ./projects/<project>/build.py sd.
Its verified sd/sd.img is converted on demand into build/<project>/deploy/.
Leave the server running: verified rebuilds are picked up automatically for new transfers.
Use --prepare-only to check and cache a conversion offline, without a paired card.

Build the V2 card with ./projects/netboot/build.py sd and flash netboot once.
Run ./netboot.py netboot for Test Firmware or ./netboot.py netboot-alt for Recovery Firmware.
Active P3 starts at 8 MiB. Project layouts control P1, P2 and P4 from 40 MiB onward.
Switching projects can replace all project partitions, including Linux.
Preserved data volumes keep their contents on compatible same-project updates.
Linux grows its compact ext4 root on boot using systemd-growfs-root.
On power-up, press Enter to boot locally, n to update now, or wait 3s for the network.
Press d then 1 for profiled authenticated RX, or 6 for the same test with
cycle profiling off. Compare --block-size 1024, 1280 and 1344 with --stats.
Press c for the net> console. Use bench for read-only RX or benchloop to
cycle the sample through reserved SD scratch and verify the final contents.
The Boot Manager defaults to 32 x 1344 bytes and 12 windows in flight.
The v5 credit extension groups windows; v4 selective requests repair missing packets.
Both use 64-bit byte offsets and authenticate each window before SD writes.
For custom layouts, update P3 on older paired cards using flash.py's Boot Manager-only option.
Compare --pace-us 100, 50, 25 and 0 with --stats. Leave the server running for
three runs of each setting to see median elapsed time including confirmation.
Only bundles with a matching layout tag and verified SHA-256 entries are served.""",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("project", nargs="?", help="built project (default: select interactively)")
    parser.add_argument("--pace-us", type=int, default=0, metavar="US",
                        help="minimum gap between data packets in microseconds (default: 0; old server: 100)")
    parser.add_argument("--no-batch", action="store_true",
                        help="disable Linux UDP segmentation (also disabled by nonzero pacing)")
    parser.add_argument("--batch", type=int, choices=range(1, 33), default=32, metavar="1..32",
                        help="maximum datagrams per UDP segmentation batch")
    parser.add_argument("--rate-mbps", type=int, default=0, help="payload rate limit, Mbps (0: unlimited)")
    parser.add_argument("--inflight-kib", type=int, default=0, help="v5 receive credit ceiling in KiB (whole windows)")
    parser.add_argument("--window", type=int, choices=deploy.WINDOWS, default=deploy.DEFAULT_WINDOW,
                        help="maximum packets per firmware buffer (default: %(default)s; negotiated with the board)")
    parser.add_argument("--block-size", type=int, choices=deploy.PAYLOADS, default=1344,
                        help="payload bytes (default: 1344; use 1024 for older cards)")
    parser.add_argument("--stats", action="store_true", help="report request timing, pacing and retransmissions")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--force", action="store_true", help="rewrite every artifact, including preserved data volumes")
    mode.add_argument("--prepare-only", action="store_true", help="prepare and verify the bundle without serving")
    args = parser.parse_args()
    if not 0 <= args.pace_us <= 1000:
        parser.error("--pace-us must be between 0 and 1000")
    if not 0 <= args.rate_mbps <= 1000 or args.rate_mbps and args.pace_us:
        parser.error("--rate-mbps must be 0..1000 and cannot be combined with --pace-us")
    if not 0 <= args.inflight_kib <= 16384:
        parser.error("--inflight-kib must be 0..16384")

    options = deploy.bundles(ROOT)
    keyfile = ROOT / "build/netboot/work/netboot.key"
    if not options:
        parser.error("No built images. Run ./projects/<project>/build.py sd first.")
    if not args.prepare_only and not keyfile.is_file():
        parser.error("Build the WKUP card first: ./projects/netboot/build.py sd")
    name = args.project or questionary.select("Deploy which build?", choices=[
        questionary.Choice(deploy.display_name(option), value=option) for option in options
    ]).unsafe_ask()
    if name not in options:
        parser.error(f"no compatible deployment for {name}; available: {', '.join(options)}")

    project, source = options[name]
    if args.prepare_only:
        with build_lock(project):
            desc, parts = deploy.snapshot(name, source)
        for filename, data in zip(deploy.slot_names(deploy.uses_data(parts), len(parts) == 6), parts):
            if data:
                print(f"  {filename:<16} {len(data):>12,} bytes")
        print(f"Verified {name}: {desc[-32:].hex()}")
        return
    key = deploy.read_key(keyfile)
    network = local_network(deploy.SERVER)
    with watch_build(name, project, key, args) as latest:
        deploy.serve(name, latest, network, pace_us=args.pace_us, stats=args.stats, batch=not args.no_batch,
                     batch_size=args.batch, rate_mbps=args.rate_mbps)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
