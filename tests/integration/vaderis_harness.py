"""Shared helpers for the Vaderis integration tests (standard library only).

ServerProcess starts the real vaderis-server binary on a free port with a
private temporary directory; RespClient speaks raw RESP over a socket so tests
can also send malformed or fragmented input.

The binary is located through the VADERIS_SERVER_BIN environment variable
(CTest sets it), falling back to common build directories.
"""

import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
IS_WINDOWS = sys.platform == "win32"
EXE = ".exe" if IS_WINDOWS else ""


def find_binary(env_name, name):
    configured = os.environ.get(env_name)
    if configured:
        return configured
    for candidate in ("build", "build/Release", "build/Debug", "cmake-build-release"):
        path = ROOT / candidate / f"{name}{EXE}"
        if path.exists():
            return str(path)
    raise unittest.SkipTest(f"{name} binary not found: set {env_name}")


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class ServerError(Exception):
    """An error reply (-ERR ...) returned by the server."""


def wait_for_connected_clients(client, expected, timeout=5.0):
    """Polls INFO clients until connected_clients equals `expected` exactly.

    A connection closed by the client (such as ServerProcess.wait_ready()'s
    probe) keeps counting until the server's thread for it notices the EOF,
    so tests that depend on the exact count must wait for it to settle.
    Raises AssertionError with the last INFO output on timeout.
    """
    needle = f"connected_clients:{expected}\r\n"
    deadline = time.monotonic() + timeout
    while True:
        info = client.call("INFO", "clients")
        info = info.decode() if isinstance(info, bytes) else info
        if needle in info:
            return
        if time.monotonic() >= deadline:
            raise AssertionError(f"connected_clients never became {expected}:\n{info}")
        time.sleep(0.02)


class RespClient:
    def __init__(self, port, host="127.0.0.1", timeout=10.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buffer = b""

    def close(self):
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    @staticmethod
    def encode(*args):
        out = [b"*%d\r\n" % len(args)]
        for arg in args:
            data = arg if isinstance(arg, bytes) else str(arg).encode("utf-8")
            out.append(b"$%d\r\n%s\r\n" % (len(data), data))
        return b"".join(out)

    def send_raw(self, data):
        self.sock.sendall(data)

    def _fill(self):
        chunk = self.sock.recv(65536)
        if not chunk:
            raise ConnectionError("server closed the connection")
        self.buffer += chunk

    def _line(self):
        while b"\r\n" not in self.buffer:
            self._fill()
        line, self.buffer = self.buffer.split(b"\r\n", 1)
        return line

    def read(self):
        """Reads one reply. Errors are returned as ServerError instances."""
        line = self._line()
        kind, rest = line[:1], line[1:]
        if kind == b"+":
            return rest.decode()
        if kind == b"-":
            return ServerError(rest.decode())
        if kind == b":":
            return int(rest)
        if kind == b"$":
            length = int(rest)
            if length < 0:
                return None
            while len(self.buffer) < length + 2:
                self._fill()
            data, self.buffer = self.buffer[:length], self.buffer[length + 2:]
            return data
        if kind == b"*":
            count = int(rest)
            if count < 0:
                return None
            return [self.read() for _ in range(count)]
        raise ValueError(f"unexpected reply line {line!r}")

    def call(self, *args):
        """Sends a command and returns its reply; raises ServerError on -ERR."""
        self.send_raw(self.encode(*args))
        reply = self.read()
        if isinstance(reply, ServerError):
            raise reply
        return reply

    def call_raw(self, *args):
        """Like call() but returns ServerError instead of raising it."""
        self.send_raw(self.encode(*args))
        return self.read()

    def is_closed_by_server(self, timeout=3.0):
        self.sock.settimeout(timeout)
        try:
            while True:
                chunk = self.sock.recv(65536)
                if not chunk:
                    return True
                self.buffer += chunk
        except (ConnectionResetError, ConnectionAbortedError):
            return True
        except socket.timeout:
            return False


class ServerProcess:
    """A vaderis-server child process with its own port and data directory."""

    def __init__(self, *extra_args, data_dir=None, password=None, env=None):
        self.binary = find_binary("VADERIS_SERVER_BIN", "vaderis-server")
        self.port = free_port()
        self.owns_dir = data_dir is None
        self.data_dir = Path(data_dir or tempfile.mkdtemp(prefix="vaderis-it-"))
        self.snapshot = self.data_dir / "dump.vdb"
        self.password = password
        self.extra_args = list(extra_args)
        self.env = dict(os.environ)
        self.env.update(env or {})
        # Make sure the tests are not affected by the developer's environment.
        for key in list(self.env):
            if key.startswith("VADERIS_") and key not in (env or {}) and key not in (
                "VADERIS_SERVER_BIN", "VADERIS_CLI_BIN"):
                del self.env[key]
        if password:
            self.env["VADERIS_PASSWORD"] = password
        self.process = None
        self.log_path = self.data_dir / "server.log"

    def command_line(self):
        args = [self.binary, "--port", str(self.port), "--snapshot-path", str(self.snapshot),
                "--save-interval", "0", "--log-level", "debug"]
        return args + self.extra_args

    def start(self, wait=True):
        self.log_file = open(self.log_path, "ab")
        flags = subprocess.CREATE_NEW_PROCESS_GROUP if IS_WINDOWS else 0
        self.process = subprocess.Popen(self.command_line(), stdout=self.log_file,
                                        stderr=subprocess.STDOUT, env=self.env, creationflags=flags)
        if wait:
            self.wait_ready()
        return self

    def wait_ready(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise RuntimeError(f"server exited with {self.process.returncode}:\n{self.log()}")
            try:
                with socket.create_connection(("127.0.0.1", self.port), timeout=0.5):
                    return
            except OSError:
                time.sleep(0.05)
        raise RuntimeError(f"server did not start listening:\n{self.log()}")

    def client(self, authenticate=True):
        client = RespClient(self.port)
        if authenticate and self.password:
            client.call("AUTH", self.password)
        return client

    def log(self):
        try:
            return self.log_path.read_text(errors="replace")
        except OSError:
            return ""

    def terminate_gracefully(self):
        """SIGTERM on POSIX, CTRL_BREAK (SIGBREAK) on Windows."""
        if IS_WINDOWS:
            self.process.send_signal(signal.CTRL_BREAK_EVENT)
        else:
            self.process.send_signal(signal.SIGTERM)

    def wait_exit(self, timeout=15.0):
        try:
            return self.process.wait(timeout=timeout)
        finally:
            self.log_file.close()

    def stop(self):
        if self.process is None or self.process.poll() is not None:
            if self.process is not None and not self.log_file.closed:
                self.log_file.close()
            return self.process.returncode if self.process else None
        try:
            self.terminate_gracefully()
            return self.wait_exit()
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
            self.log_file.close()
            raise

    def cleanup(self):
        if self.process is not None and self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        if self.process is not None and not self.log_file.closed:
            self.log_file.close()
        if self.owns_dir:
            shutil.rmtree(self.data_dir, ignore_errors=True)


class ServerTestCase(unittest.TestCase):
    """Starts one server per test (isolation) and stops it afterwards."""

    server_args = ()
    password = None

    def setUp(self):
        self.server = ServerProcess(*self.server_args, password=self.password)
        self.addCleanup(self.server.cleanup)
        self.server.start()

    def client(self):
        client = self.server.client()
        self.addCleanup(client.close)
        return client
