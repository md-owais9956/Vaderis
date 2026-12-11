"""Multiple simultaneous clients, atomicity, connection limits and idle timeouts."""

import threading
import time
import unittest

from vaderis_harness import RespClient, ServerError, ServerTestCase, wait_for_connected_clients


class ConcurrencyTests(ServerTestCase):
    def run_threads(self, count, target):
        errors = []

        def wrapper(index):
            try:
                target(index)
            except Exception as error:  # surfaced via the assertion below
                errors.append(error)

        threads = [threading.Thread(target=wrapper, args=(i,)) for i in range(count)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(timeout=60)
        self.assertEqual(errors, [])

    def test_idle_client_does_not_block_others(self):
        # The original server handled clients sequentially: this would hang.
        idle = self.client()
        idle.call("PING")
        with RespClient(self.server.port, timeout=3) as active:
            self.assertEqual(active.call("SET", "k", "v"), "OK")
        self.assertEqual(idle.call("GET", "k"), b"v")

    def test_concurrent_increments_are_atomic(self):
        clients, increments = 32, 300

        def work(_):
            with RespClient(self.server.port) as c:
                for _ in range(increments):
                    c.call("INCR", "counter")

        self.run_threads(clients, work)
        self.assertEqual(self.client().call("GET", "counter"), str(clients * increments).encode())

    def test_concurrent_mixed_workload_on_distinct_keys(self):
        def work(index):
            with RespClient(self.server.port) as c:
                for i in range(200):
                    key = f"client{index}:key{i}"
                    c.call("SET", key, f"{index}-{i}")
                    assert c.call("GET", key) == f"{index}-{i}".encode()
                    c.call("RPUSH", f"client{index}:list", str(i))
                assert c.call("LLEN", f"client{index}:list") == 200

        self.run_threads(24, work)
        self.assertEqual(self.client().call("DBSIZE"), 24 * 201)

    def test_multi_key_commands_are_atomic(self):
        # Readers must never observe a half-applied MSET.
        stop = threading.Event()
        torn = []

        def writer(_):
            with RespClient(self.server.port) as c:
                for i in range(500):
                    c.call("MSET", "x", str(i), "y", str(i))
            stop.set()

        def reader(_):
            with RespClient(self.server.port) as c:
                while not stop.is_set():
                    x, y = c.call("MGET", "x", "y")
                    if x != y:
                        torn.append((x, y))

        writer_thread = threading.Thread(target=writer, args=(0,))
        readers = [threading.Thread(target=reader, args=(i,)) for i in range(4)]
        for thread in readers + [writer_thread]:
            thread.start()
        for thread in readers + [writer_thread]:
            thread.join(timeout=60)
        self.assertEqual(torn, [])

    def test_many_simultaneous_connections(self):
        clients = [RespClient(self.server.port) for _ in range(100)]
        try:
            for index, c in enumerate(clients):
                c.call("SET", f"conn{index}", index)
            wait_for_connected_clients(clients[0], 100)
        finally:
            for c in clients:
                c.close()


class ConnectionLimitTests(ServerTestCase):
    server_args = ("--max-clients", "3")

    def test_clients_beyond_limit_are_rejected(self):
        # Fill the remaining slots only once the readiness probe's slot is
        # released, otherwise one of the "held" clients may be refused.
        first = self.client()
        wait_for_connected_clients(first, 1)
        held = [first] + [self.client() for _ in range(2)]
        for c in held:
            c.call("PING")
        with RespClient(self.server.port) as extra:
            reply = extra.read()
            self.assertIsInstance(reply, ServerError)
            self.assertIn("max number of clients", str(reply))
            self.assertTrue(extra.is_closed_by_server())
        held[0].close()
        # Once a slot frees up, new clients are accepted again.
        deadline = time.monotonic() + 5
        while True:
            with RespClient(self.server.port) as retry:
                reply = retry.call_raw("PING")
                if reply == "PONG":
                    break
            self.assertLess(time.monotonic(), deadline, "slot was never released")
            time.sleep(0.1)


class IdleTimeoutTests(ServerTestCase):
    server_args = ("--timeout", "1")

    def test_idle_clients_are_disconnected(self):
        c = self.client()
        self.assertEqual(c.call("PING"), "PONG")
        self.assertTrue(c.is_closed_by_server(timeout=5))


if __name__ == "__main__":
    unittest.main()
