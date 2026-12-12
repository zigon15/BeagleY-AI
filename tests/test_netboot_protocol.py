"""Exercise the UDP server without binding a socket or needing a paired card."""

import hashlib
import hmac
import io
import ipaddress
import unittest
from contextlib import redirect_stdout
from unittest.mock import patch

from projects.netboot import deploy


class ServerTests(unittest.TestCase):
    def setUp(self):
        self.key = bytes(range(32))
        self.data = b"\x30\x82" + bytes(range(256)) * 170
        self.desc = deploy.manifest("example", {"tiboot3.bin": self.data})
        self.parts = (self.data, b"", b"", b"", b"")
        self.peer = ("192.168.68.50", 49170)

    def request(self, op, mask=0, offset=0, *, version=2, session=1):
        magic = f"BYQ{version if op else 1}".encode()
        build = self.desc[-32:] if op else bytes(32)
        if not op and version == 3:
            build = b"BYQ3"
        body = deploy.HEADER.pack(magic, session, op, build, offset, mask)
        return body + hmac.digest(self.key, body, "sha256")

    def serve(self, requests, **options):
        stream = io.StringIO()
        with patch.object(deploy.socket, "socket") as socket, redirect_stdout(stream):
            sock = socket.return_value.__enter__.return_value
            sock.recvfrom.side_effect = [(q, self.peer) for q in requests] + [KeyboardInterrupt()]
            with self.assertRaises(KeyboardInterrupt):
                deploy.serve("example", self.key, self.desc, self.parts,
                             ipaddress.ip_network("192.168.68.0/24"), True, stats=True, **options)
        packets = []
        for call in sock.sendto.call_args_list:
            packet, peer = call.args
            self.assertEqual(peer, self.peer)
            header = deploy.HEADER.unpack_from(packet)
            self.assertEqual(header[3], self.desc[-32:])
            if header[0] == b"BYR3" and 1 <= header[2] <= 5:
                payload = packet[deploy.HEADER.size:]
                if header[-1]:
                    proof = packet[:deploy.HEADER.size + 32]
                    self.assertEqual(hmac.digest(self.key, proof, "sha256"), payload[32:64])
                    source = self.parts[header[2] - 1]
                    start, size = header[4:]
                    self.assertEqual(payload[:32], hashlib.sha256(source[start:start + size]).digest())
                    payload = payload[64:]
            else:
                self.assertEqual(hmac.digest(self.key, packet[:-32], "sha256"), packet[-32:])
                payload = packet[deploy.HEADER.size:-32]
            packets.append((header, payload))
        return packets, stream.getvalue()

    def test_chunk_proofs_cover_exact_windows_without_extra_datagrams(self):
        # A 16 KiB board negotiates eight 1280-byte packets per chunk.
        chunk = 8 * 1280
        requests = [self.request(0, deploy.CAPS | 16 << 8, version=3),
                    self.request(1, 1),  # v2 data cannot be mixed into a v3 session
                    self.request(1, 3, chunk - 1280, version=3),  # straddles two chunks
                    self.request(1, 255, version=3),
                    self.request(1, 1, version=3),  # lost proof
                    self.request(1, 7, 4 * chunk, version=3),
                    self.request(deploy.DONE, version=3)]
        packets, text = self.serve(requests, block_size=1280)
        self.assertIn("v3, 8 x 1280", text)
        self.assertIn("3 authenticated chunk hashes", text)
        self.assertIn("12 packets (1 retransmitted", text)
        self.assertEqual(len(packets), 14)
        self.assertEqual(packets[0][0][-1], deploy.CAPS | (8 << 8) | 8 | 2 | 1)
        self.assertEqual([h[-1] for h, _ in packets[1:9]], [chunk] + [0] * 7)
        self.assertEqual(b"".join(data for _, data in packets[1:9]), self.data[:chunk])
        self.assertEqual(packets[9], packets[1])
        self.assertEqual(packets[10][0][-1], len(self.data) - 4 * chunk)
        self.assertEqual(b"".join(data for _, data in packets[10:13]), self.data[4 * chunk:])
        self.assertEqual(packets[-1][0][0], b"BYR3")

    def test_v3_benchmark_hashes_only_the_requested_prefix(self):
        root = bytes(9 << 20)
        self.parts = (self.data, b"", b"", b"", root)
        self.desc = deploy.manifest("example", {"tiboot3.bin": self.data, "rootfs.ext4": root})
        limit = (8 << 20) // 1280 * 1280
        start = limit // (64 * 1280) * (64 * 1280)
        requests = [self.request(0, deploy.CAPS | 128 << 8 | deploy.BENCHMARK, version=3),
                    self.request(5, 1, start, version=3), self.request(5, 1, limit, version=3),
                    self.request(deploy.BENCH_DONE, version=3)]
        packets, text = self.serve(requests, block_size=1280)
        self.assertEqual(len(packets), 3)
        self.assertEqual(packets[1][0][-1], limit - start)
        self.assertIn("Benchmark complete", text)

    def test_packet_auth_override_rejects_v3_requests(self):
        requests = [self.request(0, deploy.CAPS | 128 << 8, version=3),
                    self.request(1, 1, version=3), self.request(1, 1),
                    self.request(deploy.DONE)]
        packets, text = self.serve(requests, packet_auth=True)
        self.assertIn("v2, 128 x 1024", text)
        self.assertEqual([h[0] for h, _ in packets], [b"BYR1", b"BYR2", b"BYR2"])
        self.assertEqual(packets[1][1], self.data[:1024])

    def test_legacy_client_with_fast_server_and_duplicate_final_block(self):
        last = len(self.data) // 1024 * 1024
        requests = [self.request(0), self.request(1, 255, version=1),
                    self.request(1, 1, last, version=1), self.request(1, 1, last, version=1),
                    self.request(deploy.DONE, version=1)]
        packets, text = self.serve(requests, window=128, block_size=1280, pace_us=25)
        self.assertEqual(packets[0], ((b"BYR1", 1, 0, self.desc[-32:], 0, 1), self.desc))
        self.assertEqual(b"".join(d for _, d in packets[1:9]), self.data[:8192])
        self.assertEqual(packets[9][1], self.data[last:])
        self.assertEqual(packets[9], packets[10])
        self.assertIn("v1, 8 x 1024", text)
        self.assertIn("3 requests (1 repeats), 10 packets (1 retransmitted", text)
        self.assertIn("Installation confirmed", text)

    def test_session_geometry_and_malformed_requests(self):
        manifest = self.request(0, deploy.CAPS | 16 << 8)
        requests = [
            self.request(1, 1), manifest[:-1], self.request(0, deploy.CAPS | 12 << 8),
            manifest, self.request(1, 1, version=1), self.request(1, 1, session=2),
            self.request(1, 1, offset=1), self.request(1, 256), self.request(1, 0),
            self.request(1, 128, offset=1280 * 32), self.request(2, 1),
            self.request(1, 1)[:-32] + bytes(32), self.request(1, 0x81),
            self.request(deploy.BENCH_DONE), self.request(deploy.FAILED),
        ]
        packets, text = self.serve(requests, window=128, block_size=1280)
        self.assertEqual([h[2] for h, _ in packets], [0, 1, 1, deploy.FAILED])
        self.assertEqual(packets[1][1], self.data[:1280])
        self.assertEqual(packets[2][1], self.data[7 * 1280:8 * 1280])
        self.assertIn("v2, 8 x 1280", text)
        self.assertIn("installation failed", text)

    def test_receive_only_runs_and_cache_hit(self):
        requests = []
        for session in range(1, 4):
            requests += [self.request(0, deploy.CAPS | 128 << 8 | deploy.BENCHMARK, session=session),
                         self.request(1, 1 << 31, session=session),
                         self.request(deploy.DONE, session=session),
                         self.request(deploy.BENCH_DONE, session=session)]
        requests += [self.request(0, deploy.CAPS | 16 << 8), self.request(deploy.DONE)]
        packets, text = self.serve(requests, window=128, block_size=1280)
        self.assertEqual(len(packets), 11)
        self.assertIn("64 x 1280", text)
        self.assertEqual(text.count("Benchmark complete"), 3)
        self.assertNotIn("Installation confirmed", text)
        self.assertIn("Last 3 runs: median", text)
        self.assertIn("cached build matches", text)
