"""Check the deployed filesystem without mounting it or running target services."""

import shutil
import subprocess
import unittest
from pathlib import Path


BUILD = Path(__file__).resolve().parents[1] / "build/debian-linux"
ROOT = BUILD / "deploy/rootfs.ext4"
MCOPY = shutil.which("mcopy") or BUILD.parents[1] / "sdk/mtools/usr/bin/mcopy"


@unittest.skipUnless(ROOT.is_file(), "prepare the debian-linux deployment first")
class DebianTests(unittest.TestCase):
    def debugfs(self, command, image=ROOT):
        return subprocess.check_output(["debugfs", "-R", command, image],
                                       text=True, stderr=subprocess.DEVNULL)

    def boot_file(self, name):
        return subprocess.check_output([MCOPY, "-i", ROOT.parent / "boot.img", f"::/{name}", "-"])

    def test_vendor_services(self):
        self.assertIn('VERSION_CODENAME=trixie', self.debugfs("cat /usr/lib/os-release"))
        units = "/etc/systemd/system"
        for directory, names in {
            "basic.target.requires": ("bbbio-set-sysconf.service",),
            "default.target.wants": ("code-server@debian.service",),
            "multi-user.target.wants": ("ssh.service", "nginx.service", "containerd.service",
                                       "docker.service", "bb-usb-gadgets.service", "beagle-camera-setup.service"),
            "sockets.target.wants": ("cockpit.socket", "docker.socket"),
        }.items():
            enabled = self.debugfs(f"ls {units}/{directory}").split()
            for name in names:
                self.assertIn(name, enabled)
                self.assertNotIn("/dev/null", self.debugfs(f"stat {units}/{name}"))
        self.assertNotIn("local.conf", self.debugfs(f"ls {units}/code-server@debian.service.d"))
        self.assertNotIn("keys.conf", self.debugfs(f"ls {units}/sshd-keygen.service.d"))
        self.assertIn("DHCP=ipv4", self.debugfs("cat /etc/systemd/network/eth0.network"))

    def test_project_modules(self):
        release = (BUILD / "work/linux/release").read_text().strip()
        self.assertIn(release, self.debugfs("ls /usr/lib/modules"))
        self.assertNotIn("arm64-k3", self.debugfs("ls /usr/lib/modules"))

    def test_vendor_login_and_ssh_regeneration(self):
        info = (BUILD / "sd/build-info.txt").read_text().splitlines()
        source = next(line.split(": ", 1)[1] for line in info if line.startswith("Debian IoT source: "))
        vendor = BUILD.parents[1] / "sdk" / source
        for path in ("/etc/shadow", "/etc/issue", "/etc/hostname", "/etc/fstab",
                     "/home/debian/.config/code-server/config.yaml", "/usr/bin/bb-regenerate-ssh-host-keys"):
            original = self.debugfs(f"cat {path}", vendor)
            self.assertTrue(original and self.debugfs(f"cat {path}") == original, path)
        self.assertIn("temppwd", self.debugfs("cat /etc/issue"))
        self.assertIn("ssh_regenerate", self.debugfs("ls /etc/bbb.io").split())
        self.assertIn("bb-regenerate-ssh-host-keys", self.debugfs("cat /usr/sbin/bbbio-set-sysconf"))

    def test_first_boot_on_sd_and_netboot(self):
        self.assertIn("/boot/firmware", self.debugfs("cat /etc/fstab"))
        self.assertIn("growpart", self.debugfs("ls /etc/bbb.io").split())
        self.assertFalse(any(line.strip() and not line.startswith(b"#")
                             for line in self.boot_file("sysconf.txt").splitlines()))
        grow = b"systemd.wants=systemd-growfs-root.service"
        self.assertNotIn(grow, (BUILD / "sd/stage/boot/extlinux/extlinux.conf").read_bytes())
        self.assertIn(grow, self.boot_file("extlinux/extlinux.conf"))
        override = self.debugfs("cat /etc/systemd/system/systemd-growfs-root.service.d/netboot.conf")
        self.assertIn("Before=bbbio-set-sysconf.service", override)
        self.assertIn("ExecStartPost=/usr/bin/rm -f /etc/bbb.io/growpart", override)
