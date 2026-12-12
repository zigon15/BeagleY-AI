"""Privileged NFS helper for netboot.py. stdin EOF releases this session's exports."""

import ipaddress
import shutil
import subprocess
import sys
from contextlib import ExitStack
from pathlib import Path

REBOOT_UNIT = Path(__file__).resolve().parent / "projects/base-linux/src/netboot/beagley-netboot-reboot.service"
REBOOT_MARKER = ".beagley-netboot-reboot"
# Include the daemons and activation socket pulled in by Debian/Ubuntu's NFS server.
NFS_UNITS = (
    "nfs-server.service", "rpcbind.service", "rpcbind.socket", "nfs-mountd.service",
    "nfs-idmapd.service", "nfsdcld.service", "rpc-statd.service", "rpc-statd-notify.service",
    "auth-rpcgss-module.service", "rpc-gssd.service", "rpc-svcgssd.service",
    "gssproxy.service", "fsidd.service",
)


def active_nfs_units() -> set[str]:
    output = subprocess.check_output([
        "systemctl", "list-units", "--plain", "--no-legend", "--no-pager",
        "--state=active,activating,reloading", *NFS_UNITS,
    ], text=True)
    return {line.split()[0] for line in output.splitlines() if line.strip()}


def stop_nfs_units(started: set[str], exportfs: str) -> None:
    if not started:
        return
    # nfs-server.service runs exportfs -au on stop. Another share may have
    # been configured or exported while this session was running.
    if subprocess.check_output([exportfs, "-s"]).strip():
        print("Other NFS exports remain; leaving their host services running.", file=sys.stderr)
        return
    subprocess.run(["systemctl", "stop", *sorted(started)], check=True, stdout=sys.stderr)


def install_reboot_unit(nfs: Path) -> None:
    units = nfs / "etc/systemd/system"
    wants = units / "multi-user.target.wants"
    wants.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(REBOOT_UNIT, units / REBOOT_UNIT.name)
    (wants / REBOOT_UNIT.name).symlink_to(Path("..") / REBOOT_UNIT.name)


def host_root(nfs: Path, archive: Path, address: str, exportfs: str) -> None:
    clients: set[str] = set()
    nfs.parent.mkdir(parents=True, exist_ok=True)
    nfs.mkdir(mode=0o700)
    try:
        subprocess.run(["tar", "--numeric-owner", "-xpf", archive, "-C", nfs], check=True, stdout=sys.stderr)
        install_reboot_unit(nfs)
        # Keep the opened file: never resolve board-writable paths as root
        # after exporting them. Every run has a fresh root and empty marker.
        with (nfs / REBOOT_MARKER).open("x") as marker, ExitStack() as cleanup:
            before = active_nfs_units()
            try:
                subprocess.run(["systemctl", "start", "rpcbind.service", "nfs-server.service"],
                               check=True, stdout=sys.stderr)
            finally:
                cleanup.callback(stop_nfs_units, active_nfs_units() - before, exportfs)
            for program in ("nfs", "mountd"):
                subprocess.run(["rpcinfo", "-t", address, program, "3"], check=True, timeout=10, stdout=sys.stderr)
            print("ready", flush=True)
            for line in sys.stdin:
                if line == "reboot\n":
                    marker.write("reboot\n")
                    marker.flush()
                    print("reboot requested", flush=True)
                    continue
                client = str(ipaddress.IPv4Address(line.rstrip("\n")))
                if client not in clients:
                    share = f"{client}:{nfs}"
                    subprocess.run([exportfs, "-i", "-o", "rw,sync,no_subtree_check,no_root_squash", share],
                                   check=True, stdout=sys.stderr)
                    clients.add(client)
                    cleanup.callback(subprocess.run, [exportfs, "-u", share], check=True, stdout=sys.stderr)
                print("exported", flush=True)
    finally:
        if not clients:
            shutil.rmtree(nfs)


if __name__ == "__main__":
    try:
        host_root(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3], sys.argv[4])
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
