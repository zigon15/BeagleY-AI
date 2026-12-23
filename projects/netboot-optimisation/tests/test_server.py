import hashlib
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import serve
from serve import BUILD, HERE, deploy


class LabTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = serve.responder(8, 32, 1344)

    def manifest(self, mode):
        body = deploy.HEADER.pack(deploy.REQUEST, 123, 0, bytes(32), 0, (64 << 8) | mode)
        return self.server.request(body + self.server.sign(body))

    def test_receive_only(self):
        self.assertIsNone(self.manifest(0))
        self.assertIsNone(self.manifest(deploy.BENCHMARK | deploy.SCRATCH))
        self.assertIsNone(self.manifest(deploy.BENCHMARK | deploy.SCRATCH | deploy.LOOP))
        for flags in (0, deploy.STREAM, deploy.PLAIN_RX, deploy.PLAIN_RX | deploy.STREAM):
            request = self.manifest(deploy.BENCHMARK | flags)
            self.assertTrue(request[3] & deploy.BENCHMARK)
        self.assertIsNone(self.server.request(bytes(deploy.HEADER.size + 32)))
        self.assertEqual(self.server.build, serve.responder(8, 32, 1344).build)
        self.assertEqual(len(self.server.parts[-1]), 8 << 20)

    def test_isolated_image(self):
        obj = BUILD / "work/obj/wkup"
        layout = (obj / "layout.h").read_text()
        key = deploy.read_key(BUILD / "work/benchmark.key")
        self.assertIn(",".join(map(str, key)), layout)
        card_key = BUILD.parent / "netboot/work/netboot.key"
        if card_key.exists():
            self.assertNotIn(",".join(map(str, deploy.read_key(card_key))), layout)
        self.assertIn(f"#define LAB_PORT {serve.PORT}", (HERE / "src/lab.h").read_text())
        self.assertNotEqual(serve.PORT, deploy.PORT)
        link = (obj / "sbl.map").read_text()
        self.assertNotRegex(link, r"\b(?:MMCSD_write|MMCSD_read|network_update|restore_local)\b")
        for hook in ("rxSwitchedIn", "rxSwitchedOut", "rxMark"):
            self.assertRegex(link, rf"\b{hook}\b")
        with (BUILD / "sd/sd.img").open("rb") as f:
            sha = hashlib.file_digest(f, "sha256").hexdigest()
        self.assertIn(f"{sha}  sd.img", (BUILD / "sd/build-info.txt").read_text())
        self.assertEqual((BUILD / "sd/stage/boot/tiboot3.bin").read_bytes(), self.server.parts[0])
