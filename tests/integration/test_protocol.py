"""RESP protocol handling over real TCP: pipelining, fragmentation, limits, malformed input."""

import time
import unittest

from vaderis_harness import RespClient, ServerError, ServerTestCase


class ProtocolTests(ServerTestCase):
    def test_pipelined_commands_in_one_packet(self):
        client = self.client()
        batch = b"".join(RespClient.encode(*cmd) for cmd in (
            ("SET", "a", "1"), ("INCR", "a"), ("GET", "a"), ("PING",), ("DEL", "a")))
        client.send_raw(batch)
        self.assertEqual([client.read() for _ in range(5)], ["OK", 2, b"2", "PONG", 1])

    def test_large_pipeline(self):
        client = self.client()
        client.send_raw(b"".join(RespClient.encode("RPUSH", "list", str(i)) for i in range(5000)))
        replies = [client.read() for _ in range(5000)]
        self.assertEqual(replies[-1], 5000)
        self.assertEqual(client.call("LINDEX", "list", "4999"), b"4999")

    def test_command_sent_one_byte_at_a_time(self):
        client = self.client()
        for byte in RespClient.encode("SET", "slow", "drip fed value"):
            client.send_raw(bytes([byte]))
            time.sleep(0.001)
        self.assertEqual(client.read(), "OK")
        self.assertEqual(client.call("GET", "slow"), b"drip fed value")

    def test_commands_split_at_awkward_boundaries(self):
        client = self.client()
        data = RespClient.encode("SET", "k", "v" * 100) + RespClient.encode("GET", "k")
        # Split inside the header, inside the length, inside the payload and between CR and LF.
        for cut in (1, 3, 7, 12, 60, len(data) - 1):
            client.send_raw(data[:cut])
            time.sleep(0.02)
            client.send_raw(data[cut:])
            self.assertEqual(client.read(), "OK")
            self.assertEqual(client.read(), b"v" * 100)

    def test_binary_safe_values_and_special_characters(self):
        client = self.client()
        values = [b"", b"\r\n", b"\x00\x01\xff", "émoji 😀 ünïcode".encode(), b"$5\r\n*1\r\n", b" "]
        for index, value in enumerate(values):
            self.assertEqual(client.call("SET", f"bin{index}", value), "OK")
            self.assertEqual(client.call("GET", f"bin{index}"), value)
            self.assertEqual(client.call("STRLEN", f"bin{index}"), len(value))
        self.assertEqual(client.call("SET", "spaced key\r\n", "v"), "OK")
        self.assertEqual(client.call("GET", "spaced key\r\n"), b"v")

    def test_large_value_round_trip(self):
        client = self.client()
        big = bytes(range(256)) * 20000  # ~5 MB
        self.assertEqual(client.call("SET", "big", big), "OK")
        self.assertEqual(client.call("STRLEN", "big"), len(big))
        self.assertEqual(client.call("GET", "big"), big)

    def test_inline_commands(self):
        client = self.client()
        client.send_raw(b"PING\r\nSET inline value\r\nGET inline\n")
        self.assertEqual([client.read() for _ in range(3)], ["PONG", "OK", b"value"])

    def test_empty_multibulk_is_ignored(self):
        client = self.client()
        client.send_raw(b"*0\r\n*1\r\n$4\r\nPING\r\n")
        self.assertEqual(client.read(), "PONG")

    def test_malformed_requests_get_error_and_disconnect(self):
        cases = [
            b"*1\r\n:5\r\n",
            b"*1\r\n$abc\r\n",
            b"*2\r\n$3\r\nGET\r\n$3\r\nabcXY",
            b"*x\r\n",
            b"*1\r\n$-7\r\n",
            b"*" + b"9" * 100,
        ]
        for payload in cases:
            with self.subTest(payload=payload):
                client = self.client()
                client.send_raw(payload)
                reply = client.read()
                self.assertIsInstance(reply, ServerError)
                self.assertIn("Protocol error", str(reply))
                self.assertTrue(client.is_closed_by_server())
        # The server keeps serving everybody else.
        self.assertEqual(self.client().call("PING"), "PONG")

    def test_unknown_command_keeps_connection_open(self):
        client = self.client()
        reply = client.call_raw("NOSUCHCOMMAND", "x")
        self.assertIsInstance(reply, ServerError)
        self.assertIn("unknown command", str(reply))
        self.assertEqual(client.call("PING"), "PONG")


class LimitTests(ServerTestCase):
    server_args = ("--max-bulk-bytes", "1kb", "--max-request-bytes", "4kb")

    def test_oversized_bulk_is_rejected_before_it_is_sent(self):
        client = self.client()
        client.send_raw(b"*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$1000000000\r\n")
        reply = client.read()
        self.assertIsInstance(reply, ServerError)
        self.assertIn("invalid bulk length", str(reply))
        self.assertTrue(client.is_closed_by_server())

    def test_oversized_request_is_rejected(self):
        client = self.client()
        args = ["RPUSH", "l"] + ["x" * 900] * 10
        client.send_raw(RespClient.encode(*args))
        reply = client.read()
        self.assertIsInstance(reply, ServerError)
        self.assertIn("max-request-bytes", str(reply))

    def test_values_within_limits_still_work(self):
        client = self.client()
        self.assertEqual(client.call("SET", "k", "x" * 1024), "OK")


if __name__ == "__main__":
    unittest.main()
