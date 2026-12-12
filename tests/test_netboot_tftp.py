"""Loopback protocol checks; no board, NFS service or sudo needed."""

import socket
import struct
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
from unittest.mock import patch

import netboot


def ack(block):
    return struct.pack("!HH", 4, block % 65536)


class TftpTests(unittest.TestCase):
    @contextmanager
    def download(self, content, **options):
        with (tempfile.TemporaryDirectory() as directory, socket.socket(type=socket.SOCK_DGRAM) as listener,
              socket.socket(type=socket.SOCK_DGRAM) as client, patch.object(netboot, "TFTP_TIMEOUT", 0.2),
              ThreadPoolExecutor(max_workers=1) as worker):
            root = Path(directory)
            (root / "Image").write_bytes(content)
            listener.bind(("127.0.0.1", 0))
            client.bind(("127.0.0.1", 0))
            client.settimeout(2)
            rrq = b"\x00\x01Image\x00octet\x00"
            for key, value in options.items():
                rrq += f"{key}\0{value}\0".encode("ascii")
            result = worker.submit(netboot.transfer, listener, rrq, client.getsockname(), root)
            first, peer = client.recvfrom(65535)
            client.connect(peer)
            yield client, first, result

    def read_blocks(self, client, first, last, content, blksize):
        for block in range(first, last + 1):
            packet = client.recv(65535)
            self.assertEqual(packet[:4], struct.pack("!HH", 3, block % 65536))
            self.assertEqual(packet[4:], content[(block - 1) * blksize:block * blksize])

    def test_window_negotiation_and_final_empty_data(self):
        content = bytes(range(128)) * 64
        with self.download(content, WindowSize=64, blksize=128, tsize=0, timeout=5) as (client, oack, result):
            self.assertEqual(oack[:2], b"\x00\x06")
            fields = oack[2:-1].split(b"\0")
            self.assertEqual(dict(zip(fields[::2], fields[1::2])),
                             {b"windowsize": b"32", b"blksize": b"128", b"tsize": b"8192"})
            self.assertEqual(client.recv(65535), oack)  # lost the first ACK 0
            client.send(ack(0))
            for first, last in ((1, 32), (33, 64), (65, 65)):
                self.read_blocks(client, first, last, content, 128)
                self.assertFalse(result.done())
                client.send(ack(last))
            result.result(timeout=2)

    def test_partial_ack_and_timeout_recover_from_last_good_block(self):
        content = bytes(range(150))  # ten 16-byte blocks including a short final one
        with self.download(content, windowsize=4, blksize=16) as (client, oack, result):
            self.assertEqual(oack[:2], b"\x00\x06")
            client.send(ack(0))
            self.read_blocks(client, 1, 4, content, 16)
            client.send(ack(2))  # block 3 lost
            self.read_blocks(client, 3, 6, content, 16)
            client.send(ack(1))  # stale
            client.send(ack(10))  # beyond what was sent
            self.read_blocks(client, 3, 6, content, 16)  # ACK 6 was lost
            client.send(ack(6))
            self.read_blocks(client, 7, 10, content, 16)
            client.send(ack(10))
            result.result(timeout=2)

    def test_stop_and_wait_without_options(self):
        content = b"a" * 512 + b"b"
        with self.download(content) as (client, first, result):
            self.assertEqual(first, b"\x00\x03\x00\x01" + content[:512])
            self.assertEqual(client.recv(65535), first)  # no ACK yet, no block 2
            client.send(ack(1))
            self.read_blocks(client, 2, 2, content, 512)
            client.send(ack(2))
            result.result(timeout=2)

    def test_old_bootstrap_options_do_not_enable_windowing(self):
        with self.download(b"", tsize=0, timeout=5, blksize=1468) as (client, oack, result):
            self.assertEqual(oack[:2], b"\x00\x06")
            fields = oack[2:-1].split(b"\0")
            self.assertEqual(dict(zip(fields[::2], fields[1::2])), {b"blksize": b"1468", b"tsize": b"0"})
            client.send(ack(0))
            self.read_blocks(client, 1, 1, b"", 1468)
            client.send(ack(1))
            result.result(timeout=2)

    def test_invalid_windowsize_rejected_before_sending_data(self):
        with self.download(b"not sent", windowsize=0) as (_, error, result):
            self.assertEqual(error[:4], struct.pack("!HH", 5, 8))
            with self.assertRaisesRegex(ValueError, "windowsize"):
                result.result(timeout=2)

    def test_single_packet_still_needs_final_ack(self):
        with self.download(b"run=test\n", windowsize=8) as (client, _, result):
            client.send(ack(0))
            self.read_blocks(client, 1, 1, b"run=test\n", 512)
            with self.assertRaises(TimeoutError):
                result.result(timeout=3)
            self.assertTrue(result.done())  # the server refused to complete the transfer

    def test_rollover_ack_zero_inside_window(self):
        with ThreadPoolExecutor(1) as worker:
            sender, client = socket.socketpair(type=socket.SOCK_DGRAM)
            with sender, client:
                packets = [struct.pack("!HH", 3, i % 65536) for i in range(65535, 65539)]
                result = worker.submit(netboot.send_window, sender, 65535, packets)
                client.settimeout(2)
                self.assertEqual([client.recv(8) for _ in packets], packets)
                client.send(ack(0))
                self.assertEqual(result.result(timeout=2), 65536)


if __name__ == "__main__":
    unittest.main()
