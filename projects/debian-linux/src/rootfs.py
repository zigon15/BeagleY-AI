"""Stage the verified BeagleY-AI IoT filesystem under fakeroot, without mounting it."""

import hashlib
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
from pathlib import Path

from dissect.extfs import ExtFS


def acl_xattr(raw):
    """Convert ext4's short ACL entries to Linux's fixed-width xattr ABI."""
    if raw[:4] != struct.pack("<I", 1):
        raise ValueError("Unexpected ext4 ACL format")
    data = bytearray(struct.pack("<I", 2))
    offset = 4
    while offset < len(raw):
        tag, perm = struct.unpack_from("<HH", raw, offset)
        offset += 4
        identifier = 0xffffffff
        if tag in (2, 8):  # Named user or group
            identifier, = struct.unpack_from("<I", raw, offset)
            offset += 4
        data.extend(struct.pack("<HHI", tag, perm, identifier))
    return bytes(data)


def extract(source, root):
    links = {}

    def copy(node, dest):
        inode = node.inode
        mode = inode.i_mode
        if stat.S_ISDIR(mode):
            dest.mkdir(exist_ok=True)
            # devtmpfs supplies device nodes on both boot paths.
            children = () if dest == root / "dev" else node.iterdir()
            for child in children:
                name = child.filename
                if name in (".", ".."):
                    continue
                if not name or "/" in name:
                    raise ValueError(f"Invalid directory entry in {dest}")
                path = dest / name
                if path.relative_to(root).as_posix() in ("boot", "lost+found", "usr/lib/modules"):
                    continue
                copy(child, path)
        elif stat.S_ISLNK(mode):
            dest.symlink_to(node.link)
        elif stat.S_ISREG(mode):
            if node.inum in links:
                os.link(links[node.inum], dest)
                return
            if inode.i_links_count > 1:
                links[node.inum] = dest
            with dest.open("xb") as out:
                shutil.copyfileobj(node.open(), out, 1 << 20)
                if out.tell() != node.size:
                    raise ValueError(f"Short read: {dest}")
        else:
            raise ValueError(f"Unsupported special file: {dest}")
        os.lchown(dest, inode.i_uid | inode.i_uid_high << 16, inode.i_gid | inode.i_gid_high << 16)
        if not stat.S_ISLNK(mode):
            dest.chmod(stat.S_IMODE(mode))
        for attr in node.xattr:
            value = acl_xattr(attr.value) if attr.name.startswith("system.posix_acl_") else attr.value
            os.setxattr(dest, attr.name, value, follow_symlinks=False)
        os.utime(dest, (inode.i_mtime, inode.i_mtime), follow_symlinks=False)

    with source.open("rb") as disk:
        copy(ExtFS(disk).root, root)


def configure(root, password):
    # Keep the same random login across repacks, without storing it in the image.
    secret = password.read_bytes().strip()
    if not re.fullmatch(rb"[0-9a-f]{32}", secret):
        raise ValueError(f"Invalid host credential file: {password}")
    salt = hashlib.sha256(secret).hexdigest()[:16]
    hashed = subprocess.check_output(["openssl", "passwd", "-6", "-salt", salt, "-stdin"],
                                     input=secret + b"\n").decode().strip()
    shadow = root / "etc/shadow"
    lines = shadow.read_text().splitlines()
    for i, line in enumerate(lines):
        fields = line.split(":")
        if fields[0] in ("root", "debian"):
            fields[1] = "!" if fields[0] == "root" else hashed
            fields[2] = ""  # Clear the vendor image's forced password change.
            lines[i] = ":".join(fields)
    shadow.write_text("\n".join(lines) + "\n")
    (root / "etc/shadow-").unlink(missing_ok=True)
    for key in (root / "etc/ssh").glob("ssh_host_*"):
        key.unlink()
    # An empty ID generates a unique ID without reapplying the vendor's
    # systemd presets (which would re-enable FAT-based provisioning).
    (root / "etc/machine-id").write_text("")
    (root / "var/lib/dbus/machine-id").unlink(missing_ok=True)
    (root / "var/lib/dbus/machine-id").symlink_to("/etc/machine-id")
    (root / "home/debian/.config/code-server/config.yaml").unlink(missing_ok=True)
    hosts = root / "etc/hosts"
    hosts.write_text(hosts.read_text().replace("BeagleBone", "beagley-ai"))
    units = root / "etc/systemd/system"
    # The vendor setup service expects its original FAT and rewrites users.
    (units / "basic.target.requires/bbbio-set-sysconf.service").unlink()
    (units / "default.target").symlink_to("/usr/lib/systemd/system/multi-user.target")
    for unit in ("bbbio-set-sysconf.service", "nginx.service", "cockpit.socket", "docker.service", "docker.socket",
                 "containerd.service", "bb-usb-gadgets.service", "beagle-camera-setup.service"):
        (units / unit).symlink_to("/dev/null")
    (root / "boot/firmware").mkdir(parents=True)


if __name__ == "__main__":
    root = Path(sys.argv[1])
    extract(Path(os.environ["DEBIAN"]), root)
    configure(root, Path(os.environ["PASSWORD"]))
