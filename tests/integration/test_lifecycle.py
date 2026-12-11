"""Server start-up, graceful shutdown, reconnection and the CLI health check."""

import os
import socket
import subprocess
import time
import unittest

from vaderis_harness import RespClient, ServerProcess, find_binary


class LifecycleTests(unittest.TestCase):
    def start(self, *args, **kwargs):
        server = ServerProcess(*args, **kwargs)
        self.addCleanup(server.cleanup)
        return server.start()

    def test_graceful_shutdown_disconnects_idle_clients(self):
        server = self.start()
        clients = [server.client() for _ in range(5)]
        for c in clients:
            self.assertEqual(c.call("PING"), "PONG")
        started = time.monotonic()
        self.assertEqual(server.stop(), 0)
        self.assertLess(time.monotonic() - started, 5)
        for c in clients:
            self.assertTrue(c.is_closed_by_server())
            c.close()
        self.assertIn("Vaderis stopped", server.log())

    def test_client_can_reconnect_after_restart(self):
        server = self.start()
        with server.client() as c:
            c.call("SET", "k", "v")
        server.stop()

        with self.assertRaises(OSError):
            socket.create_connection(("127.0.0.1", server.port), timeout=1).close()

        restarted = ServerProcess(data_dir=server.data_dir)
        restarted.port = server.port  # same address as before
        self.addCleanup(restarted.cleanup)
        restarted.start()
        with restarted.client() as c:
            self.assertEqual(c.call("GET", "k"), b"v")

    def test_port_already_in_use_fails_cleanly(self):
        first = self.start()
        second = ServerProcess(data_dir=first.data_dir)
        second.port = first.port
        self.addCleanup(second.cleanup)
        second.start(wait=False)
        self.assertEqual(second.wait_exit(), 1)
        self.assertIn("cannot listen", second.log())

    def test_invalid_configuration_is_rejected(self):
        binary = find_binary("VADERIS_SERVER_BIN", "vaderis-server")
        result = subprocess.run([binary, "--port", "99999"], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 64)
        self.assertIn("configuration error", result.stderr)

    def test_help_and_version(self):
        binary = find_binary("VADERIS_SERVER_BIN", "vaderis-server")
        result = subprocess.run([binary, "--help"], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0)
        self.assertIn("VADERIS_PASSWORD", result.stdout)
        version = subprocess.run([binary, "--version"], capture_output=True, text=True, timeout=10)
        self.assertIn("vaderis-server", version.stdout)

    def test_cli_health_check_and_commands(self):
        cli = find_binary("VADERIS_CLI_BIN", "vaderis-cli")
        server = self.start(password="pw")
        env = {k: v for k, v in os.environ.items() if not k.startswith("VADERIS_")}
        env.update({"VADERIS_PORT": str(server.port), "VADERIS_PASSWORD": "pw"})

        health = subprocess.run([cli, "--health"], capture_output=True, text=True, env=env, timeout=10)
        self.assertEqual(health.returncode, 0, health.stderr)

        out = subprocess.run([cli, "SET", "greeting", "hello world"], capture_output=True, text=True,
                             env=env, timeout=10)
        self.assertEqual(out.stdout.strip(), "OK")
        out = subprocess.run([cli, "GET", "greeting"], capture_output=True, text=True, env=env, timeout=10)
        self.assertEqual(out.stdout.strip(), '"hello world"')

        env["VADERIS_PASSWORD"] = "wrong"
        bad = subprocess.run([cli, "--health"], capture_output=True, text=True, env=env, timeout=10)
        self.assertNotEqual(bad.returncode, 0)

        server.stop()
        down = subprocess.run([cli, "--health"], capture_output=True, text=True, env=env, timeout=10)
        self.assertNotEqual(down.returncode, 0)


if __name__ == "__main__":
    unittest.main()
