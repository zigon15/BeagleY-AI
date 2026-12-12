#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["questionary==2.1.1", "tftpy==0.8.7"]
# ///
"""Host one built Linux bundle for the paired BeagleY-AI bootstrap card."""

import argparse
import fcntl
import hashlib
import ipaddress
import json
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import uuid
from collections.abc import Callable
from contextlib import contextmanager
from pathlib import Path

import questionary
from tftpy.TftpPacketFactory import TftpPacketFactory
from tftpy.TftpPacketTypes import TftpPacketOACK, TftpPacketRRQ
from tftpy.TftpShared import TftpException

ROOT = Path(__file__).resolve().parent
BOOT_ENV = ROOT / "projects/base-linux/src/netboot/uEnv.txt"
DTB = "k3-am67a-beagley-ai.dtb"
ARTIFACTS = ("rootfs.tar", "tftp/Image", f"tftp/{DTB}")
TFTP_MAX_WINDOW = 32
TFTP_TIMEOUT = 3  # seconds per attempt
TFTP_ATTEMPTS = 3
REBOOT_TIMEOUT = 10  # maximum wait for the paired card to return to U-Boot


def available_bundles() -> dict[str, Path]:
    bundles = {}
    for config in sorted((ROOT / "projects").glob("*/src/linux/defconfig")):
        project = config.parents[2].name
        bundle = ROOT / "build" / project / "ethernet"
        if all((bundle / f).is_file() for f in (*ARTIFACTS, "build-info.txt")):
            bundles[project] = bundle
    return bundles


def snapshot(project: str, bundle: Path, dest: Path) -> str:
    """Copy under the build lock; serve only files matching this manifest."""
    fd = os.open(ROOT / "projects" / project, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH)
        manifest = (bundle / "build-info.txt").read_text()
        (dest / "tftp").mkdir()
        for name in ARTIFACTS:
            matches = re.findall(r"^([0-9a-f]{64})  " + re.escape(name) + "$", manifest, re.M)
            if len(matches) != 1:
                raise RuntimeError(f"Missing or duplicate checksum for {name} in {bundle}/build-info.txt")
            path = dest / name
            shutil.copyfile(bundle / name, path)
            with path.open("rb") as file:
                if hashlib.file_digest(file, "sha256").hexdigest() != matches[0]:
                    raise RuntimeError(f"Checksum mismatch for {bundle / name}")
        release = re.search(r"^Linux: (\S+)$", manifest, re.M)
        if release is None:
            raise RuntimeError(f"Missing Linux release in {bundle}/build-info.txt")
        return release[1]
    finally:
        os.close(fd)


def local_network(host: str) -> ipaddress.IPv4Network:
    links = json.loads(subprocess.check_output(["ip", "-j", "-4", "address", "show"]))
    for link in links:
        for addr in link["addr_info"]:
            if addr["local"] == host:
                return ipaddress.IPv4Network((host, addr["prefixlen"]), strict=False)
    raise RuntimeError(f"This host does not own {host}. Check its Wi-Fi connection and router DHCP reservation.")


def tftp_options(requested: dict[str, str], size: int) -> dict[str, int]:
    """Only acknowledge requested options. Fit each IPv4 DATA packet in a 1500-byte MTU."""
    requested = {key.lower(): value for key, value in requested.items()}
    accepted = {}
    for key, minimum, maximum, cap in (
        ("blksize", 8, 65464, 1468), ("windowsize", 1, 65535, TFTP_MAX_WINDOW),
    ):
        if key in requested:
            value = requested[key]
            if not value.isdecimal() or not minimum <= int(value) <= maximum:
                raise ValueError(f"Invalid TFTP {key}")
            accepted[key] = min(int(value), cap)
    if "tsize" in requested:
        accepted["tsize"] = size
    return accepted


def send_window(sock: socket.socket, first: int, packets: list[bytes]) -> int:
    """Send one window; return the absolute block number cumulatively acknowledged."""
    for attempt in range(TFTP_ATTEMPTS):
        for index, packet in enumerate(packets):
            if index:
                time.sleep(0.000080)  # pace bursts for the bootloader's small Ethernet RX ring
            sock.send(packet)
        deadline = time.monotonic() + TFTP_TIMEOUT
        while (remaining := deadline - time.monotonic()) > 0:
            sock.settimeout(remaining)
            try:
                reply = sock.recv(516)
            except TimeoutError:
                break
            if reply.startswith(b"\0\5"):
                raise TftpException("Transfer aborted by client")
            if len(reply) != 4 or not reply.startswith(b"\0\4"):
                continue
            # Block numbers wrap at 16 bits on the wire, not in file offsets.
            distance = (int.from_bytes(reply[2:], "big") - first) % 65536
            if distance < len(packets):
                return first + distance
            if distance == 65535 and len(packets) > 1 and attempt == 0:
                # Last good block precedes the window: retransmit once promptly.
                # Ignore further identical ACKs until timeout (no resend storm).
                break
    raise TimeoutError(f"No acknowledgment for TFTP window starting at block {first}")


def transfer(listener: socket.socket, packet: bytes, peer: tuple[str, int], directory: Path) -> None:
    request = TftpPacketFactory().parse(packet)
    if not isinstance(request, TftpPacketRRQ) or request.mode != "octet":
        raise TftpException("Expected an octet read request")
    path = (directory / request.filename).resolve()
    if not path.is_relative_to(directory.resolve()):
        raise TftpException("File outside TFTP directory")
    # Keep the transfer on the listener's local IP, even on a multihomed host.
    with path.open("rb") as source, socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((listener.getsockname()[0], 0))
        sock.connect(peer)
        size = os.fstat(source.fileno()).st_size
        try:
            options = tftp_options(request.options, size)
        except ValueError:
            sock.send(struct.pack("!HH", 5, 8) + b"Invalid TFTP option\0")
            raise
        block_size = options.get("blksize", 512)
        window_size = options.get("windowsize", 1)
        started = time.monotonic()
        if options:
            oack = TftpPacketOACK()
            oack.options = options
            send_window(sock, 0, [oack.encode().buffer])  # wait for ACK 0 before sending DATA

        first = 1
        final = size // block_size + 1  # exact multiples need a zero-length terminal DATA
        while first <= final:
            last = min(first + window_size - 1, final)
            source.seek((first - 1) * block_size)
            packets = [struct.pack("!HH", 3, block % 65536) + source.read(block_size)
                       for block in range(first, last + 1)]
            # A partial ACK starts a new full window at the first missing block.
            first = send_window(sock, first, packets) + 1
        print(f"Sent {path.name}: {size} bytes in {time.monotonic() - started:.2f}s "
              f"(blksize={block_size}, windowsize={window_size})", flush=True)


def is_selector_request(packet: bytes, selection: bytes) -> bool:
    return packet.startswith(b"\0\1" + selection + b"\0octet\0")


def serve(listener: socket.socket, directory: Path, selection: bytes, downloads: set[bytes],
          network: ipaddress.IPv4Network, needs_reboot: set[str], authorize: Callable[[str], None]) -> None:
    remaining: dict[str, set[bytes]] = {}
    just_completed: set[str] = set()
    while True:
        if just_completed:
            # Service queued reads normally, but a selector already in the
            # queue can predate this board's final ACK. Wait for a fresh one.
            try:
                packet, peer = listener.recvfrom(2048, socket.MSG_DONTWAIT)
            except BlockingIOError:
                just_completed.clear()
                continue
        else:
            packet, peer = listener.recvfrom(2048)
        client = peer[0]
        # Read requests only, for three exact filenames. Never dispatch a
        # write request or an arbitrary filesystem path to the TFTP library.
        filename = packet[2:].partition(b"\0")[0]
        if not packet.startswith(b"\0\1") or ipaddress.IPv4Address(client) not in network:
            continue
        if client in remaining and not remaining[client]:
            if client in needs_reboot and client not in just_completed and is_selector_request(packet, selection):
                needs_reboot.remove(client)
                print(f"Board {client} is back in U-Boot, waiting for the next image.", flush=True)
            continue
        if filename != selection and (client not in remaining or filename not in downloads):
            continue
        try:
            transfer(listener, packet, peer, directory)
        except (TftpException, OSError, ValueError, struct.error) as error:
            print(f"TFTP transfer from {peer[0]} failed: {error}", file=sys.stderr)
            continue
        if filename != selection:
            remaining[client].discard(filename)  # transfer returned after the final ACK
            if not remaining[client]:
                just_completed.add(client)
        elif client not in remaining:
            # The card received and ACKed the paired selection. Authorize
            # just its DHCP address before answering its kernel request.
            # Finish this handshake before handling Ctrl-C: the helper and
            # reboot wait must agree on which clients have an export.
            mask = signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT})
            try:
                authorize(client)
                needs_reboot.add(client)
                remaining[client] = downloads.copy()
            finally:
                signal.pthread_sigmask(signal.SIG_SETMASK, mask)


@contextmanager
def nfs_session(nfs: Path, archive: Path, address: str, exportfs: str):
    sudo = []
    if os.geteuid() != 0:
        subprocess.run(["sudo", "-v"], check=True)
        sudo = ["sudo", "-n", "--"]
    # Keep privileges for cleanup after the sudo ticket expires. A separate
    # process group keeps terminal Ctrl-C with the TFTP server; EOF ends NFS.
    with subprocess.Popen([*sudo, "/usr/bin/python3", "-I", ROOT / "netboot_nfs.py", nfs, archive, address, exportfs],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, process_group=0) as helper:
        try:
            if helper.stdout.readline() != "ready\n":
                raise RuntimeError("NFS setup failed")
            yield helper
        finally:
            helper.stdin.close()
            if helper.wait() != 0:
                raise RuntimeError(f"NFS helper failed for {nfs}; see its error above")


def reboot_boards(listener: socket.socket, selection: bytes, clients: set[str], helper: subprocess.Popen) -> None:
    if not clients:
        return
    pending = clients.copy()
    deadline = time.monotonic() + REBOOT_TIMEOUT
    # Drop datagrams queued during the last transfer. An old selector retry
    # must not be mistaken for U-Boot coming back after Linux shuts down.
    while time.monotonic() < deadline:
        try:
            listener.recvfrom(2048, socket.MSG_DONTWAIT)
        except BlockingIOError:
            break
    helper.stdin.write("reboot\n")
    helper.stdin.flush()
    if helper.stdout.readline() != "reboot requested\n":
        raise RuntimeError("Could not request the board reboot")
    print(f"\nReboot requested. Waiting up to {REBOOT_TIMEOUT}s for U-Boot before releasing NFS.", flush=True)
    while pending and (remaining := deadline - time.monotonic()) > 0:
        listener.settimeout(remaining)
        try:
            packet, peer = listener.recvfrom(2048)
        except TimeoutError:
            break
        if peer[0] in pending and is_selector_request(packet, selection):
            pending.remove(peer[0])
            print(f"Board {peer[0]} is back in U-Boot, waiting for the next image.", flush=True)
    if pending:
        print(f"Reboot not confirmed for {', '.join(sorted(pending))}; releasing NFS anyway.", file=sys.stderr)


def host(project: str, bundle: Path) -> None:
    env = dict(line.split("=", 1) for line in BOOT_ENV.read_text().splitlines())
    address = env["netboot_host"]
    port = int(env["tftpdstp"])
    network = local_network(address)
    keyfile = ROOT / "build/base-linux/work/netboot.key"
    if not keyfile.is_file():
        raise RuntimeError("Build the bootstrap card first: ./projects/base-linux/build.py netboot-sd")
    key = keyfile.read_text().strip()
    if not re.fullmatch(r"[0-9a-f]{32}", key):
        raise RuntimeError(f"Invalid bootstrap pairing key: {keyfile}")
    exportfs = shutil.which("exportfs") or "/usr/sbin/exportfs"
    if not Path(exportfs).is_file() or not shutil.which("rpcinfo"):
        raise RuntimeError("Install nfs-kernel-server and rpcbind.")

    run = f"{project}-{uuid.uuid4().hex[:16]}"
    prefix = env["netboot_tftp"]
    nfs = Path(env["netboot_nfs"]) / run
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as listener, tempfile.TemporaryDirectory() as temp:
        listener.bind((address, port))  # also excludes a second host session
        stage = Path(temp)
        release = snapshot(project, bundle, stage)
        directory = stage / "public"
        selector = directory / prefix / key / "active.env"
        selector.parent.mkdir(parents=True)
        (stage / "tftp").rename(directory / prefix / run)
        selector.write_text(f"netboot_run={run}\n")

        selection = selector.relative_to(directory).as_posix().encode()
        downloads = {f"{prefix}/{run}/{f}".encode() for f in ("Image", DTB)}
        needs_reboot = set()
        with nfs_session(nfs, stage / "rootfs.tar", address, exportfs) as helper:
            def authorize(client: str) -> None:
                helper.stdin.write(client + "\n")
                helper.stdin.flush()
                if helper.stdout.readline() != "exported\n":
                    raise RuntimeError(f"Could not export {nfs} to {client}")
                print(f"Board {client}: {address}:{nfs} ({release})", flush=True)

            print(f"Ready: {project} ({release}) on {address}:{port}/udp. Boot the paired card.\n"
                  f"Expected /: {address}:{nfs} (nfs). Ctrl-C reboots the board and releases NFS.", flush=True)
            try:
                serve(listener, directory, selection, downloads, network, needs_reboot, authorize)
            except KeyboardInterrupt:
                reboot_boards(listener, selection, needs_reboot, helper)
                raise


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", nargs="?", help="built Ethernet project (default: select interactively)")
    args = parser.parse_args()
    bundles = available_bundles()
    if not bundles:
        sys.exit("No Ethernet bundles. Run ./projects/base-linux/build.py ethernet first.")
    project = args.project or questionary.select("Host which build for the board?", list(bundles)).unsafe_ask()
    if project not in bundles:
        parser.error(f"no complete Ethernet bundle for {project}; available: {', '.join(bundles)}")
    host(project, bundles[project])


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
