"""Expiration in real time: lazy expiry, background sweeping and TTL accuracy."""

import time
import unittest

from vaderis_harness import ServerTestCase


class ExpirationTests(ServerTestCase):
    def test_key_expires_after_px(self):
        c = self.client()
        c.call("SET", "short", "v", "PX", "300")
        self.assertEqual(c.call("GET", "short"), b"v")
        time.sleep(0.45)
        self.assertIsNone(c.call("GET", "short"))
        self.assertEqual(c.call("TTL", "short"), -2)
        self.assertEqual(c.call("EXISTS", "short"), 0)

    def test_ttl_counts_down(self):
        c = self.client()
        c.call("SET", "k", "v", "EX", "10")
        self.assertEqual(c.call("TTL", "k"), 10)
        first = c.call("PTTL", "k")
        time.sleep(0.3)
        second = c.call("PTTL", "k")
        self.assertTrue(9000 < second < first <= 10000, (first, second))

    def test_background_sweeper_removes_unaccessed_keys(self):
        c = self.client()
        for i in range(500):
            c.call("SET", f"tmp:{i}", "v", "PX", "200")
        c.call("SET", "permanent", "v")
        time.sleep(0.8)  # several sweep cycles (default every 100 ms)
        # INFO reads counters without touching the expired keys themselves.
        info = c.call("INFO").decode()
        self.assertIn("expired_keys:500", info)
        self.assertIn("db0:keys=1,expires=0", info)

    def test_overwrite_and_persist_semantics(self):
        c = self.client()
        c.call("SET", "k", "v", "PX", "300")
        c.call("SET", "k", "v2")  # SET without options removes the TTL
        c.call("SET", "j", "v", "PX", "300")
        c.call("PERSIST", "j")
        c.call("SET", "a", "x", "PX", "300")
        c.call("APPEND", "a", "y")  # APPEND keeps the TTL
        time.sleep(0.45)
        self.assertEqual(c.call("GET", "k"), b"v2")
        self.assertEqual(c.call("GET", "j"), b"v")
        self.assertIsNone(c.call("GET", "a"))

    def test_expired_aggregate_is_recreated_empty(self):
        c = self.client()
        c.call("RPUSH", "l", "old1", "old2")
        c.call("PEXPIRE", "l", "100")
        time.sleep(0.25)
        self.assertEqual(c.call("RPUSH", "l", "new"), 1)
        self.assertEqual(c.call("LRANGE", "l", "0", "-1"), [b"new"])
        self.assertEqual(c.call("TTL", "l"), -1)


if __name__ == "__main__":
    unittest.main()
