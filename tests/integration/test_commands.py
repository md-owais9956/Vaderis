"""Every command family over the network, including argument errors and AUTH."""

import unittest

from vaderis_harness import RespClient, ServerError, ServerTestCase


class CommandTests(ServerTestCase):
    def assert_error(self, client, *args, contains=""):
        reply = client.call_raw(*args)
        self.assertIsInstance(reply, ServerError, f"{args} should fail, got {reply!r}")
        self.assertIn(contains, str(reply))

    def test_strings(self):
        c = self.client()
        self.assertEqual(c.call("SET", "k", "v"), "OK")
        self.assertEqual(c.call("GET", "k"), b"v")
        self.assertIsNone(c.call("GET", "missing"))
        self.assertEqual(c.call("SETNX", "k", "x"), 0)
        self.assertEqual(c.call("GETSET", "k", "w"), b"v")
        self.assertEqual(c.call("APPEND", "k", "123"), 4)
        self.assertEqual(c.call("STRLEN", "k"), 4)
        self.assertEqual(c.call("MSET", "a", "1", "b", "2"), "OK")
        self.assertEqual(c.call("MGET", "a", "b", "nope"), [b"1", b"2", None])
        self.assertEqual(c.call("INCR", "a"), 2)
        self.assertEqual(c.call("DECRBY", "a", "5"), -3)
        self.assertIsNone(c.call("SET", "k", "z", "NX"))
        self.assertEqual(c.call("SET", "k", "z", "XX", "PX", "100000"), "OK")
        self.assertGreater(c.call("PTTL", "k"), 99000)

    def test_argument_errors(self):
        c = self.client()
        self.assert_error(c, "GET", contains="wrong number of arguments for 'get'")
        self.assert_error(c, "SET", "k", contains="wrong number of arguments")
        self.assert_error(c, "MSET", "a", "1", "b", contains="wrong number of arguments")
        self.assert_error(c, "SET", "k", "v", "EX", "nope", contains="not an integer")
        self.assert_error(c, "SET", "k", "v", "WHAT", contains="syntax error")
        self.assert_error(c, "EXPIRE", "k", "1.5", contains="not an integer")
        self.assert_error(c, "SELECT", "999", contains="out of range")
        c.call("SET", "text", "hello")
        self.assert_error(c, "INCR", "text", contains="not an integer")
        self.assertEqual(c.call("GET", "text"), b"hello")
        self.assert_error(c, "LPUSH", "text", "x", contains="WRONGTYPE")

    def test_keys_type_and_expiry_commands(self):
        c = self.client()
        c.call("MSET", "user:1", "a", "user:2", "b", "order:1", "c")
        self.assertEqual(sorted(c.call("KEYS", "user:*")), [b"user:1", b"user:2"])
        self.assertEqual(sorted(c.call("KEYS", "*:1")), [b"order:1", b"user:1"])
        self.assertEqual(c.call("KEYS", "user:[2]"), [b"user:2"])
        self.assertEqual(c.call("EXISTS", "user:1", "user:1", "zzz"), 2)
        self.assertEqual(c.call("TYPE", "user:1"), "string")
        self.assertEqual(c.call("EXPIRE", "user:1", "100"), 1)
        self.assertEqual(c.call("TTL", "user:1"), 100)
        self.assertEqual(c.call("PERSIST", "user:1"), 1)
        self.assertEqual(c.call("TTL", "user:1"), -1)
        self.assertEqual(c.call("DEL", "user:1", "user:2", "missing"), 2)
        self.assertEqual(c.call("DBSIZE"), 1)

    def test_lists_sets_hashes(self):
        c = self.client()
        self.assertEqual(c.call("RPUSH", "l", "a", "b", "c"), 3)
        self.assertEqual(c.call("LRANGE", "l", "0", "-1"), [b"a", b"b", b"c"])
        self.assertEqual(c.call("RPOP", "l", "2"), [b"c", b"b"])
        self.assertEqual(c.call("LSET", "l", "0", "A"), "OK")
        self.assertEqual(c.call("LPOP", "l"), b"A")
        self.assertEqual(c.call("EXISTS", "l"), 0)

        self.assertEqual(c.call("SADD", "s", "x", "y", "x"), 2)
        self.assertEqual(sorted(c.call("SMEMBERS", "s")), [b"x", b"y"])
        self.assertEqual(c.call("SREM", "s", "x", "y"), 2)
        self.assertEqual(c.call("TYPE", "s"), "none")

        self.assertEqual(c.call("HSET", "h", "f1", "v1", "f2", "v2"), 2)
        pairs = c.call("HGETALL", "h")
        self.assertEqual(dict(zip(pairs[::2], pairs[1::2])), {b"f1": b"v1", b"f2": b"v2"})
        self.assertEqual(sorted(c.call("HKEYS", "h")), [b"f1", b"f2"])
        self.assertEqual(c.call("HDEL", "h", "f1"), 1)
        self.assertEqual(c.call("HLEN", "h"), 1)

    def test_select_is_per_connection(self):
        first, second = self.client(), self.client()
        self.assertEqual(first.call("SELECT", "5"), "OK")
        first.call("SET", "k", "in-db-5")
        self.assertIsNone(second.call("GET", "k"))
        second.call("SELECT", "5")
        self.assertEqual(second.call("GET", "k"), b"in-db-5")
        self.assertEqual(first.call("FLUSHDB"), "OK")
        self.assertIsNone(second.call("GET", "k"))

    def test_info_and_quit(self):
        c = self.client()
        c.call("SET", "a", "1")
        info = c.call("INFO").decode()
        self.assertIn("vaderis_version:", info)
        self.assertIn("connected_clients:", info)
        self.assertIn("db0:keys=1,expires=0", info)
        self.assertEqual(c.call("QUIT"), "OK")
        self.assertTrue(c.is_closed_by_server())


class AuthTests(ServerTestCase):
    password = "correct horse battery staple"

    def test_commands_require_auth(self):
        with RespClient(self.server.port) as c:
            reply = c.call_raw("GET", "k")
            self.assertIsInstance(reply, ServerError)
            self.assertIn("NOAUTH", str(reply))
            self.assertIn("WRONGPASS", str(c.call_raw("AUTH", "wrong")))
            self.assertEqual(c.call("AUTH", self.password), "OK")
            self.assertEqual(c.call("SET", "k", "v"), "OK")

    def test_authentication_is_per_connection(self):
        authed = self.server.client()
        authed.call("SET", "secret", "value")
        authed.close()
        with RespClient(self.server.port) as anonymous:
            self.assertIn("NOAUTH", str(anonymous.call_raw("GET", "secret")))


if __name__ == "__main__":
    unittest.main()
