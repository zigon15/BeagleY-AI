"""Project layout, direct flashing and authenticated card sizing, without devices."""
import hashlib
import hmac
import io
import ipaddress
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest.mock import patch

import flash
from projects.netboot import deploy, image, partitions


class ProjectLayoutTests(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.enterContext(patch.dict(os.environ, PATH=f"{flash.ROOT}/sdk/mtools/usr/bin:{os.environ['PATH']}"))
        self.enterContext(redirect_stdout(io.StringIO()))
        self.boot = self.folder / "boot"
        self.boot.mkdir()
        (self.boot / "app").write_bytes(b"firmware")
        (self.boot / "tiboot3.bin").write_bytes(b"\x30\x82" + bytes(1022))
        self.sd = self.folder / "sd/sd.img"
        self.sd.parent.mkdir()
        self.p1 = dict(number=1, filesystem="fat32", size_mib=64, label="BOOT")
        self.p2 = dict(number=2, filesystem="fat32", size_mib="remaining", label="DATA", update="preserve")
        self.p4 = dict(number=4, filesystem="raw", size_mib="remaining")

    def make(self, table, sources):
        partitions.pack({"partitions": table}, self.sd, 0xbee12345, sources)
        with self.sd.open("rb") as disk:
            digest = hashlib.file_digest(disk, "sha256").hexdigest()
        self.sd.with_name("build-info.txt").write_text(f"{digest}  sd.img\n")
        return image.prepare("demo", self.sd)

    def test_spec_rejects_unsafe_layouts(self):
        for table in [[], [self.p2], [self.p1, self.p1], [self.p1, self.p2, self.p4],
                      [dict(self.p1, number=3)], [dict(self.p1, size_mib=63)],
                      [dict(self.p1, update="preserve")], [dict(self.p1, filesystem="raw")],
                      [self.p1, dict(self.p2, start=0)], [self.p1, dict(self.p2, size_mib=True)],
                      [self.p1, dict(self.p2, size_mib=1<<32)], [self.p1, dict(self.p2, update="merge")]]:
            with self.subTest(table=table), self.assertRaises(ValueError):
                partitions.parse({"partitions": table})

    def test_p4_is_a_distinct_authenticated_operation(self):
        raw = self.folder/"log"
        raw.write_bytes(b"record"*256)
        desc, parts = self.make([self.p1,self.p4], {1:self.boot,4:raw})
        self.assertEqual(desc[:8], b"BYAI-v06")
        self.assertEqual(len(desc),344)
        self.assertFalse(parts[4])
        self.assertEqual(parts[5],raw.read_bytes())
        server = deploy.Responder(bytes(32),desc,parts,False)
        body = deploy.HEADER.pack(deploy.REQUEST,42,deploy.P4_OP,server.build,0,1)
        request = server.request(body+server.sign(body))
        progress = deploy.TransferProgress(42,128<<8)
        _, packet = next(server.packets(request,progress))
        self.assertEqual(packet[deploy.HEADER.size+64:],raw.read_bytes()[:1024])
        self.assertEqual(packet[deploy.HEADER.size+32:deploy.HEADER.size+64],
                         server.sign(packet[:deploy.HEADER.size+32]))
        self.assertEqual(deploy.HEADER.unpack_from(packet)[2],9)
        self.assertIsNone(server.request(body+bytes(32)))

    def test_ext4_data_is_independent_of_linux(self):
        volume = self.folder/"data.ext4"
        subprocess.run(["mkfs.ext4","-q","-F","-b","4096",volume,"4096"],check=True)
        table = [self.p1, dict(self.p2,filesystem="ext4",size_mib=24), self.p4]
        raw = self.folder/"raw"
        raw.write_bytes(b"xyz")
        _, parts = self.make(table,{1:self.boot,2:volume,4:raw})
        self.assertFalse(parts[1] or parts[2])
        self.assertEqual(parts[4],volume.read_bytes())
        self.assertEqual(parts[5],b"xyz"+bytes(509))
        with volume.open("r+b") as disk:
            disk.truncate(8<<20)
        with self.assertRaisesRegex(ValueError,"ext4 filesystem size"):
            self.make(table,{1:self.boot,2:volume,4:raw})

    def test_expandable_fat32_and_capacity_negotiation(self):
        data = self.folder/"assets"
        (data/"models").mkdir(parents=True)
        model = b"example"*1200
        (data/"models/test.bin").write_bytes(model)
        desc, parts = self.make([self.p1,self.p2],{1:self.boot,2:data})
        self.assertEqual(image.prepare("demo",self.sd),(desc,parts))
        server = deploy.Responder(bytes(32),desc,parts,False)
        with self.assertRaises(ValueError):
            server.for_card(0)
        with self.assertRaises(ValueError):
            server.for_card(110*2048)
        blocks = 62333952
        resized = server.for_card(blocks)
        start = deploy.LAYOUT["PROJECT_LBA"]+64*2048
        self.assertEqual(struct.unpack_from("<II",resized.parts[4],28),(start,blocks-start))
        self.assertEqual(struct.unpack_from("<II",resized.parts[4],6*512+28),(start,blocks-start))
        self.assertNotEqual(resized.build,server.build)
        self.assertEqual(resized.build,hashlib.sha256(resized.desc[:-32]).digest())
        self.assertEqual(hashlib.sha256(resized.parts[4]).digest(),resized.desc[216:248])
        volume = self.folder/"expanded.img"
        volume.write_bytes(resized.parts[4])
        self.assertEqual(subprocess.check_output(["mcopy","-i",volume,"::models/test.bin","-"]),model)
        # The signed capacity offer selects the same manifest as offline sizing.
        request = deploy.HEADER.pack(deploy.REQUEST,11,0,bytes(32),blocks,64<<8)
        with patch.object(deploy.socket, "socket") as mock:
            sock = mock.return_value.__enter__.return_value
            sock.recvfrom.side_effect = [(request+server.sign(request),("192.168.1.9",49170)),KeyboardInterrupt()]
            with self.assertRaises(KeyboardInterrupt):
                deploy.serve("demo",lambda: server,ipaddress.ip_network("192.168.1.0/24"))
        packet = sock.sendto.call_args.args[0]
        self.assertEqual(packet[deploy.HEADER.size:-32],resized.desc)
        self.assertTrue(hmac.compare_digest(packet[-32:],server.sign(packet[:-32])))
        # Flash the identical template into a regular file and check the
        # volume size and model data at the standalone P2 location.
        with self.sd.open("rb") as source, volume.open("w+b") as target:
            template = flash.project_template(source.read(512),self.sd.stat().st_size)
            flash.write_custom(source,target,flash.prepare_custom(source,blocks*512,template))
            target.flush()
            mbr = flash.read_sector(target,0)
            first, size = struct.unpack_from("<II",mbr,470)
            self.assertEqual(first,65*2048)
            self.assertEqual(first+size,blocks)
            self.assertEqual(struct.unpack_from("<II",flash.read_sector(target,first),28),(first,size))
        self.assertEqual(subprocess.check_output(["mcopy","-i",f"{volume}@@{first*512}",
                                                  "::models/test.bin","-"]),model)
