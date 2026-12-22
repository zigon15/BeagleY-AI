"""Stage the verified BeagleY-AI IoT filesystem under fakeroot, without mounting it."""

import os
import shutil
import stat
import struct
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


if __name__ == "__main__":
    root = Path(sys.argv[1])
    extract(Path(os.environ["DEBIAN"]), root)
    # The project supplies the kernel and FAT contents. BeagleBoard's first-boot
    # service expects that partition mounted here, as specified in its fstab.
    (root / "boot/firmware").mkdir(parents=True)
