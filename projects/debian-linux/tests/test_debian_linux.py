"""Check the deployed filesystem without mounting it or running target services."""

import shutil
import subprocess
import unittest
from pathlib import Path


BUILD = Path(__file__).resolve().parents[3] / "build/debian-linux"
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
        deps = self.debugfs(f"cat /usr/lib/modules/{release}/modules.dep")
        for module in ("overlay", "bridge", "br_netfilter", "veth", "nf_tables", "nft_compat",
                       "nft_masq", "nft_chain_nat", "xt_MASQUERADE", "xt_nat",
                       "libcomposite", "usb_f_ncm", "usb_f_acm",
                       "cdns-csi2rx", "j721e-csi2rx", "imx219"):
            self.assertIn(f"/{module}.ko:", deps)

    def test_debug_console(self):
        self.assertIn(b"console=ttyS2,1000000n8", self.boot_file("extlinux/extlinux.conf"))
        override = self.debugfs("cat /etc/systemd/system/serial-getty@ttyS2.service.d/console.conf")
        self.assertIn("TTYReset=no", override.splitlines())
        self.assertIn("ExecStart=\nExecStart=-/sbin/agetty ", override)
        self.assertIn("--local-line", override.split())
        self.assertIn("--8bits", override)
        self.assertIn(" 1000000 - ", override)
        self.assertNotIn("--keep-baud", override)

    def test_zram_and_wifi(self):
        release = (BUILD / "work/linux/release").read_text().strip()
        modules = f"/usr/lib/modules/{release}"
        deps = self.debugfs(f"cat {modules}/modules.dep")
        self.assertRegex(deps, r"/zram\.ko: .*zsmalloc\.ko")
        self.assertIn("[zram0]", self.debugfs("cat /usr/lib/systemd/zram-generator.conf").splitlines())

        aliases = self.debugfs(f"cat {modules}/modules.alias")
        self.assertIn("alias sdio:c*v0097d4077* cc33xx_sdio", aliases)
        self.assertIn("alias platform:cc33xx cc33xx", aliases)
        self.assertIn("iwd.service", self.debugfs("ls /etc/systemd/system/multi-user.target.wants"))
        self.assertIn("DHCP=ipv4", self.debugfs("cat /etc/systemd/network/wlan0.network"))
        config = (BUILD / "work/linux/config").read_text().splitlines()
        for option in ("SWAP", "RFKILL", "KEYS", "CRYPTO_USER_API_HASH", "CRYPTO_USER_API_SKCIPHER"):
            self.assertIn(f"CONFIG_{option}=y", config)
        for name in ("regulatory.db", "regulatory.db.p7s", "ti-connectivity/cc33xx_2nd_loader.bin",
                     "ti-connectivity/cc33xx_fw.bin", "ti-connectivity/cc33xx-conf.bin"):
            self.assertRegex(self.debugfs(f"stat /usr/lib/firmware/{name}"), r"Size: [1-9]")

    def test_peripheral_device_tree(self):
        dtb = BUILD / "sd/stage/boot/k3-am67a-beagley-ai.dtb"
        self.assertEqual(self.boot_file(dtb.name), dtb.read_bytes())

        def prop(node, name):
            return subprocess.check_output(["fdtget", dtb, node, name], text=True).strip()

        mmc = prop("/aliases", "mmc2")
        self.assertEqual(prop(mmc, "status"), "okay")
        self.assertEqual(prop(mmc + "/wifi@2", "compatible"), "ti,cc3300")
        self.assertEqual(prop(mmc + "/wifi@2", "interrupts"), "5 1")
        self.assertEqual(prop("/bus@f0000/usb@f900000", "status"), "okay")
        self.assertEqual(prop("/bus@f0000/usb@f900000/usb@31000000", "dr_mode"), "otg")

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
        standalone = (BUILD / "sd/stage/boot/extlinux/extlinux.conf").read_bytes()
        self.assertEqual(standalone.count(grow), 1)
        self.assertIn(b"root=PARTUUID=bee10003-02", standalone)
        deployed = self.boot_file("extlinux/extlinux.conf")
        self.assertEqual(deployed.count(grow), 1)
        self.assertIn(b"root=PARTUUID=bee16704-02", deployed)
        override = self.debugfs("cat /etc/systemd/system/systemd-growfs-root.service.d/netboot.conf")
        self.assertIn("Before=bbbio-set-sysconf.service", override)
        self.assertIn("ExecStartPost=/usr/bin/rm -f /etc/bbb.io/growpart", override)
