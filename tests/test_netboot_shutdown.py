"""Netboot shutdown checks using loopback TFTP and simulated host services."""

import io
import ipaddress
import socket
import subprocess
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import Mock, patch

import netboot
import netboot_nfs as nfs


class RebootTests(unittest.TestCase):
    selection = b"board/key/active.env"
    rrq = b"\0\1" + selection + b"\0octet\0windowsize\0" + b"32\0"

    def test_retries_until_both_files_are_acknowledged_then_waits_for_next_run(self):
        board = ("192.0.2.1", 1234)
        selector = (self.rrq, board)
        image = (b"\0\1run/Image\0octet\0", board)
        dtb = (b"\0\1run/board.dtb\0octet\0", board)
        listener, authorize = Mock(), Mock()
        listener.recvfrom.side_effect = [
            image,  # not paired yet
            selector, image, dtb,  # DTB fails during transfer
            selector, image, dtb,  # retry completes
            BlockingIOError(),  # no queued retries
            selector, image, dtb, selector, KeyboardInterrupt(),
        ]
        needs_reboot = set()
        with (patch.object(netboot, "transfer", side_effect=[None, None, TimeoutError(), None, None, None]) as send,
              redirect_stderr(io.StringIO()), redirect_stdout(io.StringIO()) as output, self.assertRaises(KeyboardInterrupt)):
            netboot.serve(listener, Path("."), self.selection, {b"run/Image", b"run/board.dtb"},
                          ipaddress.IPv4Network("192.0.2.0/24"), needs_reboot, authorize)
        self.assertEqual([call.args[1:3] for call in send.call_args_list],
                         [selector, image, dtb, selector, image, dtb])
        authorize.assert_called_once_with(board[0])
        self.assertEqual(output.getvalue().count("is back in U-Boot"), 1)
        helper = Mock()
        netboot.reboot_boards(listener, self.selection, needs_reboot, helper)
        self.assertEqual(helper.mock_calls, [])  # Ctrl-C can release NFS immediately

    def test_queued_selector_does_not_skip_reboot_or_block_another_board(self):
        first, second = ("192.0.2.1", 1234), ("192.0.2.2", 1234)
        image = b"\0\1run/Image\0octet\0"
        dtb = b"\0\1run/board.dtb\0octet\0"
        selector1, selector2 = (self.rrq, first), (self.rrq, second)
        listener, authorize = Mock(), Mock()
        listener.recvfrom.side_effect = [
            selector1, (image, first), (dtb, first),
            selector1, selector2, BlockingIOError(),  # stale RRQ from first; second can still boot
            (image, second), (dtb, second), BlockingIOError(),
            selector2, KeyboardInterrupt(),
        ]
        needs_reboot = set()
        with (patch.object(netboot, "transfer") as send, redirect_stdout(io.StringIO()), self.assertRaises(KeyboardInterrupt)):
            netboot.serve(listener, Path("."), self.selection, {b"run/Image", b"run/board.dtb"},
                          ipaddress.IPv4Network("192.0.2.0/24"), needs_reboot, authorize)
        self.assertEqual([call.args[1:3] for call in send.call_args_list],
                         [selector1, (image, first), (dtb, first), selector2, (image, second), (dtb, second)])
        self.assertEqual(needs_reboot, {first[0]})

    def test_waits_for_fresh_paired_selector_without_serving_it(self):
        with (socket.socket(type=socket.SOCK_DGRAM) as listener, socket.socket(type=socket.SOCK_DGRAM) as board,
              socket.socket(type=socket.SOCK_DGRAM) as stranger, redirect_stdout(io.StringIO()) as output,
              patch.object(netboot, "REBOOT_TIMEOUT", 1)):
            listener.bind(("127.0.0.1", 0))
            board.bind(("127.0.0.1", 0))
            stranger.bind(("127.0.0.2", 0))
            address = listener.getsockname()
            helper = Mock(stdout=io.StringIO("reboot requested\n"))

            def reboot():
                stranger.sendto(self.rrq, address)
                board.sendto(b"\0\1old/Image\0octet\0", address)
                board.sendto(self.rrq, address)

            helper.stdin.flush.side_effect = reboot
            netboot.reboot_boards(listener, self.selection, {"127.0.0.1"}, helper)
            helper.stdin.write.assert_called_once_with("reboot\n")
            self.assertIn("127.0.0.1 is back in U-Boot", output.getvalue())
            listener.setblocking(False)
            with self.assertRaises(BlockingIOError):
                listener.recvfrom(2048)
            with self.assertRaises(BlockingIOError):
                board.recv(2048, socket.MSG_DONTWAIT)

    def test_queued_selector_does_not_confirm_an_unreachable_board(self):
        with (socket.socket(type=socket.SOCK_DGRAM) as listener, socket.socket(type=socket.SOCK_DGRAM) as board,
              patch.object(netboot, "REBOOT_TIMEOUT", 0.1), redirect_stdout(io.StringIO()),
              redirect_stderr(io.StringIO()) as errors):
            listener.bind(("127.0.0.1", 0))
            board.sendto(self.rrq, listener.getsockname())
            helper = Mock(stdout=io.StringIO("reboot requested\n"))
            netboot.reboot_boards(listener, self.selection, {"127.0.0.1"}, helper)
            self.assertIn("Reboot not confirmed for 127.0.0.1", errors.getvalue())

    def test_no_board_skips_request_and_wait(self):
        listener, helper = Mock(), Mock()
        netboot.reboot_boards(listener, self.selection, set(), helper)
        self.assertEqual(listener.mock_calls, [])
        self.assertEqual(helper.mock_calls, [])


class NfsTests(unittest.TestCase):
    def test_reboot_marker_and_scoped_cleanup_on_eof(self):
        with (tempfile.TemporaryDirectory() as directory, redirect_stdout(io.StringIO()) as replies,
              patch("sys.stdin", io.StringIO("192.0.2.1\nreboot\n")),
              patch.object(nfs, "active_nfs_units", side_effect=[
                  {"rpcbind.socket"}, {"rpcbind.socket", "rpcbind.service", "nfs-server.service"},
              ]),
              patch.object(subprocess, "run") as run, patch.object(subprocess, "check_output", return_value=b"")):
            root = Path(directory) / "test-run"
            nfs.host_root(root, Path("rootfs.tar"), "192.0.2.2", "exportfs")
            self.assertEqual(replies.getvalue().splitlines(), ["ready", "exported", "reboot requested"])
            self.assertEqual((root / nfs.REBOOT_MARKER).read_text(), "reboot\n")
            unit = root / "etc/systemd/system/multi-user.target.wants" / nfs.REBOOT_UNIT.name
            self.assertEqual(unit.read_text(), nfs.REBOOT_UNIT.read_text())
            commands = [call.args[0] for call in run.call_args_list]
            self.assertEqual(commands[-2:], [
                ["exportfs", "-u", f"192.0.2.1:{root}"],
                ["systemctl", "stop", "nfs-server.service", "rpcbind.service"],
            ])

    def test_no_client_removes_unused_root_and_leaves_existing_services(self):
        with (tempfile.TemporaryDirectory() as directory, redirect_stdout(io.StringIO()), patch("sys.stdin", io.StringIO()),
              patch.object(nfs, "active_nfs_units", return_value={"nfs-server.service", "rpcbind.service"}),
              patch.object(subprocess, "run") as run):
            root = Path(directory) / "unused"
            nfs.host_root(root, Path("rootfs.tar"), "192.0.2.2", "exportfs")
            self.assertFalse(root.exists())
            commands = [call.args[0][:2] for call in run.call_args_list]
            self.assertNotIn(["exportfs", "-u"], commands)
            self.assertNotIn(["systemctl", "stop"], commands)

    def test_other_exports_keep_their_services(self):
        with (patch.object(subprocess, "check_output", return_value=b"/another 192.0.2.3(rw)\n"),
              patch.object(subprocess, "run") as run, redirect_stderr(io.StringIO())):
            nfs.stop_nfs_units({"nfs-server.service"}, "exportfs")
            run.assert_not_called()

    def test_partial_start_failure_still_releases_new_units(self):
        def fail_start(command, **kwargs):
            if command[:2] == ["systemctl", "start"]:
                raise subprocess.CalledProcessError(1, command)

        with (tempfile.TemporaryDirectory() as directory,
              patch.object(nfs, "active_nfs_units", side_effect=[set(), {"rpcbind.socket"}]),
              patch.object(subprocess, "run", side_effect=fail_start) as run,
              patch.object(subprocess, "check_output", return_value=b"")):
            root = Path(directory) / "failed"
            with self.assertRaises(subprocess.CalledProcessError):
                nfs.host_root(root, Path("rootfs.tar"), "192.0.2.2", "exportfs")
            self.assertFalse(root.exists())
            self.assertEqual(run.call_args.args[0], ["systemctl", "stop", "rpcbind.socket"])
