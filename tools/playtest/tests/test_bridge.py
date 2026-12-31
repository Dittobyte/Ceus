#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for bridge.py against fake_game.py."""
from __future__ import annotations

import json
from pathlib import Path
import socket
import sys
import threading
import unittest

PLAYTEST_DIR = Path(__file__).resolve().parent.parent
if str(PLAYTEST_DIR) not in sys.path:
    sys.path.insert(0, str(PLAYTEST_DIR))

from bridge import (  # noqa: E402
    BridgeClient,
    BridgeCommandError,
    BridgeDisconnectedError,
    BridgeError,
    BridgeResultTooLargeError,
    BridgeTimeoutError,
    MAX_BATCH_CMDS,
    split_batch_chunks,
)
from fake_game import FakeGameServer  # noqa: E402


class BridgeTests(unittest.TestCase):
    def test_basic_commands_and_help_levels(self) -> None:
        srv = FakeGameServer(level="code")
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=5.0)
            client.connect()
            self.assertEqual(client.ping(), "pong")
            st = client.state()
            self.assertEqual(st["phase"], "code")
            h = client.help()
            self.assertIn("data.species", h)
            self.assertEqual(h["data.species"]["level"], "code")
            self.assertEqual(h["player.pos"]["level"], "frozen")
            self.assertEqual(h["lab.step"]["level"], "full")
            self.assertTrue(client.supports_batch())
            client.close()
        finally:
            srv.stop()

    def test_batch_chunking_and_overflow_resplit(self) -> None:
        # Force a batch result cap (10 KiB) smaller than 8 x 2500 B (~20 KiB) so bridge.py
        # must split the batch in half automatically without failing tests!
        srv = FakeGameServer(level="code", max_result_bytes=8192, max_batch_result_bytes=10000)
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=5.0)
            client.connect()
            cmds = ["fake.big 2500"] * 8
            res = client.batch(cmds, max_cmds=8)
            self.assertEqual(len(res), 8)
            self.assertTrue(all(r["ok"] and len(r["result"]["blob"]) == 2500 for r in res))

            # Single command exceeding single-result limit is flagged as tool_fault per line,
            # leaving neighboring commands in the batch unaffected.
            mixed = ["ping", "fake.big 9000", "ping"]
            mres = client.batch(mixed, max_cmds=8)
            self.assertEqual(len(mres), 3)
            self.assertTrue(mres[0]["ok"])
            self.assertFalse(mres[1]["ok"])
            self.assertTrue(mres[1].get("tool_fault"))
            self.assertTrue(mres[2]["ok"])

            # Direct single call exceeding buffer raises BridgeResultTooLargeError
            with self.assertRaises(BridgeResultTooLargeError):
                client.call("fake.big 9000")
            client.close()
        finally:
            srv.stop()

    def test_batch_fallback_when_server_lacks_batch(self) -> None:
        srv = FakeGameServer(level="code", disabled_commands={"batch"})
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=5.0)
            client.connect()
            self.assertFalse(client.supports_batch())
            res = client.batch(["ping", "data.species 25", "calc.exp 100 20 15"])
            self.assertEqual(len(res), 3)
            self.assertTrue(all(r["ok"] for r in res))
            client.close()
        finally:
            srv.stop()

    def test_split_batch_chunks_respects_count_and_bytes(self) -> None:
        cmds = [f"data.species {i}" for i in range(1, 260)]
        chunks = split_batch_chunks(cmds, max_cmds=100, max_bytes=1024)
        self.assertGreater(len(chunks), 2)
        self.assertEqual(sum(len(c) for c in chunks), 259)
        for ch in chunks:
            self.assertLessEqual(len(ch), 100)
        with self.assertRaises(BridgeError):
            split_batch_chunks(["x" * 5000])

    def test_out_of_order_replies(self) -> None:
        # Custom tiny echo server that returns id 2 before id 1 on the wire
        srv_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv_sock.bind(("127.0.0.1", 0))
        srv_sock.listen(1)
        port = srv_sock.getsockname()[1]

        def serve() -> None:
            conn, _ = srv_sock.accept()
            try:
                line = conn.recv(4096).decode("utf-8").strip()
                req = json.loads(line)
                # Send an earlier-queued id=999 reply first, then the requested id
                conn.sendall((json.dumps({"id": 999, "ok": True, "tick": 5, "result": "other"}) + "\n").encode())
                conn.sendall((json.dumps({"id": req["id"], "ok": True, "tick": 6, "result": "pong"}) + "\n").encode())
            finally:
                conn.close()
                srv_sock.close()

        t = threading.Thread(target=serve, daemon=True)
        t.start()
        client = BridgeClient(port, default_timeout=5.0, reconnect_attempts=0)
        client.connect()
        self.assertEqual(client.ping(), "pong")
        self.assertEqual(client.last_tick, 6)
        client.close()
        t.join(timeout=2.0)

    def test_reconnect_after_single_drop(self) -> None:
        srv = FakeGameServer(level="code", faults={"kind": "drop", "on_cmd": "ping", "once": True})
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=5.0, reconnect_attempts=1)
            client.connect()
            self.assertEqual(client.ping(), "pong")
            client.close()
        finally:
            srv.stop()

    def test_timeout_and_level_error(self) -> None:
        srv = FakeGameServer(level="code")
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=5.0)
            client.connect()
            with self.assertRaises(BridgeCommandError):
                client.call("lab.step 1")  # needs full, running at code
            with self.assertRaises(BridgeTimeoutError):
                client.call("fake.fault hang 2.0", timeout=0.3)
            client.close()
        finally:
            srv.stop()

    def test_disconnect_without_reconnect(self) -> None:
        srv = FakeGameServer(level="code", faults={"kind": "drop", "on_cmd": "ping"})
        port = srv.start()
        try:
            client = BridgeClient(port, default_timeout=2.0, reconnect_attempts=0)
            client.connect()
            with self.assertRaises(BridgeDisconnectedError):
                client.ping()
            client.close()
        finally:
            srv.stop()


if __name__ == "__main__":
    unittest.main()
