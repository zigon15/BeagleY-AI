"""Exercise the UDP server without binding a socket or needing a paired card."""

import errno
import hashlib
import hmac
import io
import ipaddress
import mmap
import struct
import tempfile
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

    def request(self, op, mask=0, offset=0, *, version=4, session=1, desc=None):
        magic = f"BYQ{version}".encode()
        build = (desc or self.desc)[-32:] if op else bytes(32)
        body = deploy.HEADER.pack(magic, session, op, build, offset, mask)
        return body + hmac.digest(self.key, body, "sha256")

    def serve(self, requests, *, pace_us=0, batch=True, segment_error=None, **options):
        stream = io.StringIO()
        server = deploy.Responder(self.key, self.desc, self.parts, True, **options)
        with patch.object(deploy.socket, "socket") as socket, redirect_stdout(stream):
            sock = socket.return_value.__enter__.return_value
            sock.recvfrom.side_effect = [(q, self.peer) for q in requests] + [KeyboardInterrupt()]
            def segment(packets, ancillary, flags, peer):
                if segment_error:
                    raise segment_error
                self.assertEqual(ancillary, [(deploy.socket.IPPROTO_UDP, 103, struct.pack("=H", len(packets[0])))])
                self.assertEqual(flags, 0)
                self.assertTrue(1 < len(packets) <= 32)
                self.assertEqual(len(set(map(len, packets))), 1)
                for packet in packets:
                    sock.sendto(packet, peer)
                return sum(map(len, packets))
            sock.sendmsg.side_effect = segment
            with self.assertRaises(KeyboardInterrupt):
                deploy.serve("example", lambda: server, ipaddress.ip_network("192.168.68.0/24"),
                             pace_us=pace_us, stats=True, batch=batch)
            self.sendmsg_calls = sock.sendmsg.call_count
        packets = []
        for call in sock.sendto.call_args_list:
            packet, peer = call.args
            self.assertEqual(peer, self.peer)
            header = deploy.HEADER.unpack_from(packet)
            self.assertEqual(header[3], self.desc[-32:])
            self.assertEqual(header[0], b"BYR4")
            if 1 <= header[2] <= 5:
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

    def test_udp_segmentation_preserves_proofs_gaps_and_short_tail(self):
        block = 1344
        requests = [self.request(0, 128 << 8), self.request(1, (1 << 24) - 1),
                    self.request(1, 0x1ff, 24 * block), self.request(1, 0b10101),
                    self.request(deploy.DONE)]
        expected, _ = self.serve(requests, batch=False, block_size=block)
        self.assertEqual(self.sendmsg_calls, 0)
        self.assertEqual(b"".join(data for _, data in expected[1:34]), self.data)
        packets, text = self.serve(requests, block_size=block)
        self.assertEqual(packets, expected)
        self.assertIn("64 x 1344", text)
        self.assertIn("33 packets in 3 batches", text)
        packets, text = self.serve(requests, block_size=block,
                                   segment_error=OSError(errno.EOPNOTSUPP, "unsupported"))
        self.assertEqual(self.sendmsg_calls, 1)
        self.assertEqual(packets, expected)
        self.assertIn("segmentation unavailable", text)
        packets, _ = self.serve(requests, block_size=block, pace_us=1)
        self.assertEqual(packets, expected)
        self.assertEqual(self.sendmsg_calls, 0)

    def test_reload_pins_manifest_retries_and_data_to_each_session(self):
        old = deploy.Responder(self.key, self.desc, self.parts, False)
        data = b"\x30\x82" + b"new" * 200
        desc = deploy.manifest("example", {"tiboot3.bin": data})
        new = deploy.Responder(self.key, desc, (data, b"", b"", b"", b""), False)
        current = old
        other = ("192.168.68.51", 49170)
        manifest = self.request(0, 8 << 8)

        def requests():
            nonlocal current
            yield manifest, self.peer
            yield self.request(1, 1), self.peer
            current = new
            yield manifest, self.peer  # delayed duplicate
            yield manifest, other
            yield self.request(1, 1, desc=desc), self.peer  # wrong build
            yield self.request(1, 1, desc=desc), other
            yield self.request(1, 1, 1024), self.peer  # beyond the new file's size
            yield self.request(deploy.DONE), self.peer
            yield manifest, self.peer
            current = old
            clock.perf_counter_ns.return_value += 3_000_000_000
            yield manifest, other  # reboot after a lost DONE, same session ID
            raise KeyboardInterrupt

        with (patch.object(deploy.socket, "socket") as socket, patch.object(deploy, "time") as clock,
              redirect_stdout(io.StringIO())):
            clock.perf_counter_ns.return_value = 1
            sock = socket.return_value.__enter__.return_value
            sock.recvfrom.side_effect = requests()
            with self.assertRaises(KeyboardInterrupt):
                deploy.serve("example", lambda: current, ipaddress.ip_network("192.168.68.0/24"))
        packets = [call.args[0] for call in sock.sendto.call_args_list]
        self.assertEqual([deploy.HEADER.unpack_from(p)[3] for p in packets],
                         [old.build, old.build, old.build, new.build, new.build,
                          old.build, old.build, new.build, old.build])
        self.assertEqual(packets[0], packets[2])
        self.assertEqual(packets[4][deploy.HEADER.size + 64:], data)
        self.assertEqual(packets[5][deploy.HEADER.size:], self.data[1024:2048])

    def test_chunk_proofs_cover_exact_windows_without_extra_datagrams(self):
        # A 16 KiB board negotiates eight 1280-byte packets per chunk.
        chunk = 8 * 1280
        requests = [self.request(0, 16 << 8),
                    self.request(1, 1, version=3),
                    self.request(1, 3, chunk - 1280),  # straddles two chunks
                    self.request(1, 255),
                    self.request(1, 1),  # lost proof
                    self.request(1, 7, 4 * chunk),
                    self.request(deploy.DONE)]
        packets, text = self.serve(requests, block_size=1280)
        self.assertIn("v4, 8 x 1280", text)
        self.assertIn("3 authenticated chunk hashes", text)
        self.assertIn("12 packets (1 retransmitted", text)
        self.assertEqual(len(packets), 14)
        self.assertEqual(packets[0][0][-1], (8 << 8) | 2 | 1)
        self.assertEqual([h[-1] for h, _ in packets[1:9]], [chunk] + [0] * 7)
        self.assertEqual(b"".join(data for _, data in packets[1:9]), self.data[:chunk])
        self.assertEqual(packets[9], packets[1])
        self.assertEqual(packets[10][0][-1], len(self.data) - 4 * chunk)
        self.assertEqual(b"".join(data for _, data in packets[10:13]), self.data[4 * chunk:])
        self.assertEqual(packets[-1][0][0], b"BYR4")

    def test_benchmark_hashes_only_the_requested_prefix(self):
        root = bytes(9 << 20)
        self.parts = (self.data, b"", b"", b"", root)
        self.desc = deploy.manifest("example", {"tiboot3.bin": self.data, "rootfs.ext4": root})
        limit = (8 << 20) // 1280 * 1280
        start = limit // (64 * 1280) * (64 * 1280)
        requests = [self.request(0, 128 << 8 | deploy.BENCHMARK),
                    self.request(5, 1, start), self.request(5, 1, limit),
                    self.request(deploy.BENCH_DONE)]
        packets, text = self.serve(requests, block_size=1280)
        self.assertEqual(len(packets), 3)
        self.assertEqual(packets[1][0][-1], limit - start)
        self.assertIn("Benchmark complete", text)

    def test_stream_requires_negotiation_and_bounded_aligned_credit(self):
        self.data = b"\x30\x82" + bytes(900000)
        self.parts = (self.data, b"", b"", b"", b"")
        self.desc = deploy.manifest("stream", {"tiboot3.bin": self.data})
        mode = (64 << 8) | deploy.STREAM | deploy.BENCHMARK | (64 << 16)
        grant = deploy.GRANT + 1
        requests = [self.request(0, 64 << 8), self.request(grant, 1, version=5),
                    self.request(0, mode), self.request(grant, 4, version=5),
                    self.request(grant, 1, offset=1344, version=5),
                    self.request(grant, 3, version=4), self.request(grant, 3, version=5),
                    self.request(1, 1 << 31), self.request(deploy.BENCH_DONE)]
        packets, text = self.serve(requests, block_size=1344, inflight_kib=126)
        self.assertEqual(len(packets), 2 + 96 + 1 + 1)
        self.assertEqual(b''.join(p for h,p in packets[2:98]), self.data[:96*1344])
        self.assertIn("v5, 32 x 1344", text)
        self.assertEqual(packets[98], packets[33])

    def test_scratch_benchmark_stops_at_last_complete_window(self):
        root = bytes(2 << 20)
        self.parts = (self.data, b"", b"", b"", root)
        self.desc = deploy.manifest("example", {"tiboot3.bin": self.data, "rootfs.ext4": root})
        chunk = 32 * 1344
        limit = (1 << 20) // chunk * chunk
        mode = 64 << 8 | deploy.SCRATCH
        requests = [self.request(0, mode), self.request(0, mode | deploy.BENCHMARK | deploy.PLAIN_RX),
                    self.request(0, mode | deploy.BENCHMARK), self.request(5, 0xffffffff, limit - chunk),
                    self.request(5, 1, limit), self.request(deploy.DONE), self.request(deploy.BENCH_DONE)]
        packets, text = self.serve(requests, block_size=1344)
        self.assertEqual([h[2] for h, _ in packets], [0] + [5] * 32 + [deploy.BENCH_DONE])
        self.assertEqual(packets[1][0][-1], chunk)
        self.assertIn("SD scratch", text)

    def test_no_legacy_manifest_or_packet_fallback(self):
        requests = [self.request(0, 128 << 8, version=v) for v in (1, 2, 3)]
        requests += [self.request(0), self.request(0, 128 << 8)]
        requests += [self.request(1, 1, version=v) for v in (1, 2, 3)]
        packets, _ = self.serve(requests)
        self.assertEqual([h[2] for h, _ in packets], [0])

    def test_64_bit_root_length_and_authenticated_byte_offset(self):
        boundary = 1 << 32
        with tempfile.TemporaryFile() as disk:
            disk.seek(boundary)
            disk.write(b"above 4 GiB")
            disk.flush()
            root = mmap.mmap(disk.fileno(), 0, access=mmap.ACCESS_READ)
            self.addCleanup(root.close)
            self.parts = (*self.parts[:-1], root)
            self.desc = deploy.manifest("large", {"tiboot3.bin": self.data, "rootfs.ext4": root})
            self.assertEqual(len(self.desc), 280)
            self.assertEqual(struct.unpack_from("<Q", self.desc, 48 + 4 * 40)[0], len(root))
            transfer = deploy.TransferProgress(1, 128 << 8)
            def replies(start):
                return list(deploy.replies(self.request(5, 1, start), self.key, self.desc,
                                           self.parts, False, transfer=transfer))
            [packet] = replies(boundary)
            self.assertEqual(deploy.HEADER.unpack_from(packet)[4:], (boundary, 11))
            self.assertEqual(packet[deploy.HEADER.size + 64:], b"above 4 GiB")
            proof = packet[:deploy.HEADER.size + 32]
            self.assertEqual(proof[-32:], hashlib.sha256(b"above 4 GiB").digest())
            self.assertEqual(packet[len(proof):len(proof) + 32], hmac.digest(self.key, proof, "sha256"))
            self.assertEqual(replies(boundary + 1024), [])

    def test_duplicate_final_block(self):
        last = len(self.data) // 1024 * 1024
        requests = [self.request(0, 8 << 8), self.request(1, 255),
                    self.request(1, 1, last), self.request(1, 1, last), self.request(deploy.DONE)]
        packets, text = self.serve(requests, pace_us=25)
        self.assertEqual(packets[0], ((b"BYR4", 1, 0, self.desc[-32:], 0, (8 << 8) | 1), self.desc))
        self.assertEqual(b"".join(d for _, d in packets[1:9]), self.data[:8192])
        self.assertEqual(packets[9][1], self.data[last:])
        self.assertEqual(packets[9], packets[10])
        self.assertIn("v4, 8 x 1024", text)
        self.assertIn("3 requests (1 repeats), 10 packets (1 retransmitted", text)
        self.assertIn("Installation confirmed", text)

    def test_session_geometry_and_malformed_requests(self):
        manifest = self.request(0, 16 << 8)
        requests = [
            self.request(1, 1), manifest[:-1], self.request(0, 12 << 8),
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
        self.assertIn("v4, 8 x 1280", text)
        self.assertIn("installation failed", text)

    def test_receive_only_runs_and_cache_hit(self):
        requests = [self.request(0, 128 << 8 | deploy.PLAIN_RX)]  # invalid without BENCHMARK
        for session in range(1, 7):
            mode = deploy.BENCHMARK | (deploy.PLAIN_RX if session % 2 else 0)
            requests += [self.request(0, 128 << 8 | mode, session=session),
                         self.request(1, 1 << 31, session=session),
                         self.request(deploy.DONE, session=session),
                         self.request(deploy.BENCH_DONE, session=session)]
        requests += [self.request(0, 16 << 8), self.request(deploy.DONE)]
        packets, text = self.serve(requests, window=128, block_size=1280)
        self.assertEqual(len(packets), 20)
        self.assertIn("64 x 1280", text)
        self.assertEqual(text.count("Benchmark complete (plain RX)"), 3)
        self.assertEqual(text.count("Benchmark complete (profiled RX)"), 3)
        self.assertNotIn("Installation confirmed", text)
        self.assertEqual(text.count("Last 3 runs: median"), 2)
        self.assertIn("cached build matches", text)
