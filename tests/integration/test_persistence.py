"""Snapshot persistence across real process restarts."""

import shutil
import tempfile
import time
import unittest
from pathlib import Path

from vaderis_harness import ServerProcess


class PersistenceTests(unittest.TestCase):
    def setUp(self):
        self.data_dir = Path(tempfile.mkdtemp(prefix="vaderis-persist-"))
        self.addCleanup(shutil.rmtree, self.data_dir, True)

    def start(self, *args):
        server = ServerProcess(*args, data_dir=self.data_dir)
        self.addCleanup(server.cleanup)
        return server.start()

    def populate(self, client):
        client.call("SET", "string", "value")
        client.call("SET", "binary", b"\x00\r\n\xff")
        client.call("SET", "ttl", "soon", "EX", "1000")
        client.call("SET", "short", "gone", "PX", "300")
        client.call("RPUSH", "list", "a", "b", "c")
        client.call("SADD", "set", "x", "y")
        client.call("HSET", "hash", "f", "v")
        client.call("SELECT", "7")
        client.call("SET", "in-db-7", "yes")
        client.call("SELECT", "0")

    def verify(self, client):
        self.assertEqual(client.call("GET", "string"), b"value")
        self.assertEqual(client.call("GET", "binary"), b"\x00\r\n\xff")
        self.assertEqual(client.call("LRANGE", "list", "0", "-1"), [b"a", b"b", b"c"])
        self.assertEqual(sorted(client.call("SMEMBERS", "set")), [b"x", b"y"])
        self.assertEqual(client.call("HGET", "hash", "f"), b"v")
        ttl = client.call("TTL", "ttl")
        self.assertTrue(990 <= ttl <= 1000, ttl)  # absolute deadline survived
        client.call("SELECT", "7")
        self.assertEqual(client.call("GET", "in-db-7"), b"yes")
        client.call("SELECT", "0")

    def test_save_command_and_restart(self):
        server = self.start("--save-on-shutdown", "no")
        with server.client() as c:
            self.populate(c)
            self.assertEqual(c.call("SAVE"), "OK")
            self.assertGreater(c.call("LASTSAVE"), 0)
            c.call("SET", "after-save", "not persisted")
        self.assertEqual(server.stop(), 0)

        restarted = self.start()
        with restarted.client() as c:
            self.verify(c)
            self.assertIsNone(c.call("GET", "after-save"))

    def test_graceful_shutdown_writes_snapshot(self):
        server = self.start()
        with server.client() as c:
            self.populate(c)
        self.assertEqual(server.stop(), 0)  # SIGTERM / CTRL_BREAK
        self.assertIn("saved", server.log())

        restarted = self.start()
        with restarted.client() as c:
            self.verify(c)

    def test_keys_expiring_while_offline_are_not_restored(self):
        server = self.start()
        with server.client() as c:
            self.populate(c)
            self.assertEqual(c.call("SAVE"), "OK")
        server.stop()
        time.sleep(0.4)  # "short" (300 ms) expires while the server is down
        restarted = self.start()
        with restarted.client() as c:
            self.assertIsNone(c.call("GET", "short"))
            self.assertEqual(c.call("GET", "string"), b"value")

    def test_shutdown_command_modes(self):
        server = self.start()
        with server.client() as c:
            c.call("SET", "k", "v")
            self.assertEqual(c.call("SHUTDOWN", "NOSAVE"), "OK")
            self.assertTrue(c.is_closed_by_server())
        self.assertEqual(server.wait_exit(), 0)
        self.assertFalse((self.data_dir / "dump.vdb").exists())

        server = self.start("--save-on-shutdown", "no")
        with server.client() as c:
            c.call("SET", "k", "v")
            self.assertEqual(c.call("SHUTDOWN", "SAVE"), "OK")
        self.assertEqual(server.wait_exit(), 0)
        restarted = self.start()
        with restarted.client() as c:
            self.assertEqual(c.call("GET", "k"), b"v")

    def test_periodic_auto_save(self):
        server = self.start("--save-interval", "1", "--save-on-shutdown", "no")
        with server.client() as c:
            c.call("SET", "auto", "saved")
            deadline = time.monotonic() + 5
            while not (self.data_dir / "dump.vdb").exists():
                self.assertLess(time.monotonic(), deadline, "auto-save never happened")
                time.sleep(0.1)
            info = c.call("INFO", "persistence").decode()
            self.assertIn("last_save_status:ok", info)
        server.stop()
        restarted = self.start()
        with restarted.client() as c:
            self.assertEqual(c.call("GET", "auto"), b"saved")

    def test_corrupted_snapshot_prevents_startup_and_is_preserved(self):
        server = self.start()
        with server.client() as c:
            self.populate(c)
            c.call("SAVE")
        server.stop()

        snapshot = self.data_dir / "dump.vdb"
        data = bytearray(snapshot.read_bytes())
        data[len(data) // 2] ^= 0xFF
        snapshot.write_bytes(bytes(data))

        broken = ServerProcess(data_dir=self.data_dir)
        self.addCleanup(broken.cleanup)
        broken.start(wait=False)
        self.assertEqual(broken.wait_exit(), 2)
        self.assertIn("checksum mismatch", broken.log())
        self.assertEqual(snapshot.read_bytes(), bytes(data))  # not overwritten

    def test_truncated_snapshot_prevents_startup(self):
        server = self.start()
        with server.client() as c:
            self.populate(c)
            c.call("SAVE")
        server.stop()
        snapshot = self.data_dir / "dump.vdb"
        snapshot.write_bytes(snapshot.read_bytes()[:-10])

        broken = ServerProcess(data_dir=self.data_dir)
        self.addCleanup(broken.cleanup)
        broken.start(wait=False)
        self.assertEqual(broken.wait_exit(), 2)

    def test_persistence_disabled(self):
        server = self.start("--persistence", "no")
        with server.client() as c:
            c.call("SET", "k", "v")
            self.assertIn("persistence is disabled", str(c.call_raw("SAVE")))
        self.assertEqual(server.stop(), 0)
        self.assertFalse((self.data_dir / "dump.vdb").exists())


if __name__ == "__main__":
    unittest.main()
