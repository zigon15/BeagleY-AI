#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1", "tqdm==4.67.1"]
# ///
"""Serve deterministic, authenticated RX benchmark traffic on UDP 1071."""
import argparse
import hashlib
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = ROOT / "build" / HERE.name
sys.path.insert(0, str(ROOT))
from projects.netboot import deploy

PORT = 1071


class Benchmark(deploy.Responder):
    def request(self, packet):
        parsed = super().request(packet)
        if parsed is None:
            return None
        _, op, _, flags = parsed
        if op == 0 and (not flags & deploy.BENCHMARK or flags & deploy.SCRATCH):
            return None
        return parsed


def responder(mib, window, block_size):
    key = deploy.read_key(BUILD / "work/benchmark.key")
    _, parts = deploy.read_bundle(HERE.name, BUILD / "deploy")
    data = hashlib.shake_256(b"BeagleY-AI netboot RX v1").digest(mib << 20)
    desc = deploy.manifest(HERE.name, {"tiboot3.bin": parts[0], "rootfs.ext4": data})
    return Benchmark(key, desc, (*parts[:-1], data), False, window, block_size)


def main():
    from netboot import local_network
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Use bench or profile at the opt> prompt. The smaller of the host and board "
        "sample limits applies. The benchmark key is separate from the Boot Manager key."))
    parser.add_argument("--mib", type=int, choices=(8, 64, 256, 1024), default=64)
    parser.add_argument("--window", type=int, choices=deploy.WINDOWS, default=32)
    parser.add_argument("--block-size", type=int, choices=deploy.PAYLOADS, default=1344)
    parser.add_argument("--pace-us", type=int, default=0)
    parser.add_argument("--stats", action="store_true")
    args = parser.parse_args()
    if not 0 <= args.pace_us <= 1000:
        parser.error("--pace-us must be 0..1000")
    deploy.PORT = PORT
    network = local_network(deploy.SERVER)
    server = responder(args.mib, args.window, args.block_size)
    deploy.serve(HERE.name, lambda: server, network, pace_us=args.pace_us, stats=args.stats)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, RuntimeError, ValueError) as error:
        sys.exit(str(error))
