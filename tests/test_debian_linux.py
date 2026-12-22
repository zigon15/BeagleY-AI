"""Check the deployed filesystem without mounting it or running target services."""

import subprocess
import unittest
from pathlib import Path


BUILD = Path(__file__).resolve().parents[1] / "build/debian-linux"
ROOT = BUILD / "deploy/rootfs.ext4"


@unittest.skipUnless(ROOT.is_file(), "prepare the debian-linux deployment first")
class DebianTests(unittest.TestCase):
    def debugfs(self, command):
        return subprocess.check_output(["debugfs", "-R", command, ROOT],
                                       text=True, stderr=subprocess.DEVNULL)

    def test_headless_services_and_project_modules(self):
        self.assertIn('VERSION_CODENAME=trixie', self.debugfs("cat /usr/lib/os-release"))
        release = (BUILD / "work/linux/release").read_text().strip()
        self.assertIn(release, self.debugfs("ls /usr/lib/modules"))
        self.assertNotIn("arm64-k3", self.debugfs("ls /usr/lib/modules"))
        units = "/etc/systemd/system"
        self.assertIn("multi-user.target", self.debugfs(f"stat {units}/default.target"))
        self.assertIn("ssh.service", self.debugfs(f"ls {units}/multi-user.target.wants"))
        self.assertIn("code-server@debian.service", self.debugfs(f"ls {units}/default.target.wants"))
        override = self.debugfs(f"cat {units}/code-server@debian.service.d/local.conf")
        self.assertIn("--bind-addr 127.0.0.1:3000 --auth password", override)
        self.assertNotIn("config.yaml", self.debugfs("ls /home/debian/.config/code-server"))
        self.assertIn("DHCP=ipv4", self.debugfs("cat /etc/systemd/network/eth0.network"))

    def test_fresh_ssh_identity_and_private_login(self):
        self.assertNotIn("ssh_host_", self.debugfs("ls /etc/ssh"))
        self.assertIn("Size: 0", self.debugfs("stat /etc/machine-id"))
        self.assertIn("sshd-keygen.service", self.debugfs("ls /etc/systemd/system/ssh.service.wants"))
        self.assertIn("ConditionPathExists=!/etc/ssh/ssh_host_ed25519_key",
                      self.debugfs("cat /etc/systemd/system/sshd-keygen.service.d/keys.conf"))
        password = BUILD / "work/debian-password"
        self.assertEqual(password.stat().st_mode & 0o777, 0o600)
        entries = dict(line.split(":")[:2] for line in self.debugfs("cat /etc/shadow").splitlines())
        self.assertEqual(entries["root"], "!")
        self.assertTrue(entries["debian"].startswith("$6$"))
        hashed = subprocess.check_output(["openssl", "passwd", "-6", "-salt",
                                          entries["debian"].split("$")[2], "-stdin"],
                                         input=password.read_bytes()).decode().strip()
        self.assertTrue(hashed == entries["debian"])
