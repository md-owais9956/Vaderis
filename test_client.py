"""Vaderis smoke-test client.

Runs a sequence of commands against a running Vaderis server and verifies
every reply. Works against a local server or a remote deployment:

    python test_client.py                                # 127.0.0.1:6379
    python test_client.py --host 203.0.113.10 --port 6379
    VADERIS_PASSWORD=... python test_client.py --host my-vps.example.com

The password is read from the VADERIS_PASSWORD environment variable (or
--password, which is visible in shell history). Exit code 0 = all passed.

The test writes and then deletes its own keys (name, language, project,
counter, ...). Do not point it at a database whose data uses those names.
"""

import argparse
import os
import socket
import sys
import time

HOST = "127.0.0.1"
PORT = 6379
PASSWORD = ""


def encode_command(*args):
    """Encode a command using the Redis RESP array format."""
    result = f"*{len(args)}\r\n"

    for arg in args:
        arg = str(arg)
        encoded = arg.encode("utf-8")
        result += f"${len(encoded)}\r\n"
        result += arg + "\r\n"

    return result.encode("utf-8")


def read_line(sock):
    """Read bytes until CRLF."""
    data = b""

    while not data.endswith(b"\r\n"):
        chunk = sock.recv(1)

        if not chunk:
            raise ConnectionError("Incomplete response")

        data += chunk

    return data[:-2]


def read_exact(sock, length):
    """Read exactly the requested number of bytes."""
    data = bytearray()

    while len(data) < length:
        chunk = sock.recv(length - len(data))

        if not chunk:
            raise ConnectionError("Incomplete bulk response")

        data.extend(chunk)

    return bytes(data)


def read_response(sock):
    """Decode a RESP response."""
    prefix = read_exact(sock, 1)

    if prefix == b"+":
        return read_line(sock).decode("utf-8", errors="replace")

    if prefix == b"-":
        message = read_line(sock).decode(
            "utf-8", errors="replace"
        )
        return f"ERROR: {message}"

    if prefix == b":":
        return int(read_line(sock))

    if prefix == b"$":
        length = int(read_line(sock))

        if length == -1:
            return None

        data = read_exact(sock, length)

        if read_exact(sock, 2) != b"\r\n":
            raise ValueError("Invalid bulk string terminator")

        return data.decode("utf-8", errors="replace")

    if prefix == b"*":
        count = int(read_line(sock))

        if count == -1:
            return None

        return [read_response(sock) for _ in range(count)]

    raise ValueError(f"Unknown RESP prefix: {prefix!r}")


def command(sock, *args, expected=None, validator=None):
    """Send a command, print its result, and optionally verify it."""
    sock.sendall(encode_command(*args))
    response = read_response(sock)

    print(f"> {' '.join(map(str, args))}")
    print("(nil)" if response is None else response)

    if validator is not None:
        passed = validator(response)
    elif expected is not None:
        passed = response == expected
    else:
        passed = None

    if passed is True:
        print("[PASS]")
    elif passed is False:
        print("[FAIL]")

    print()

    if passed is False:
        raise AssertionError(
            f"Unexpected response for {' '.join(map(str, args))}: "
            f"{response!r}"
        )

    return response


def run_tests():
    print("=" * 50)
    print("             VADERIS SERVER TESTS")
    print("=" * 50)
    print()

    with socket.create_connection((HOST, PORT), timeout=10) as client:
        print(f"Connected to Vaderis at {HOST}:{PORT}\n")

        if PASSWORD:
            print("=== AUTHENTICATION ===\n")
            client.sendall(encode_command("AUTH", PASSWORD))
            reply = read_response(client)
            print("> AUTH ********")
            print(reply)
            if reply != "OK":
                raise AssertionError(f"AUTH failed: {reply!r}")
            print("[PASS]\n")

        # -------------------------------
        # 1. Basic commands
        # -------------------------------
        print("=== BASIC COMMAND TESTS ===\n")

        command(client, "PING", expected="PONG")
        command(client, "PING", "hello", expected="hello")

        command(client, "SET", "name", "Owais", expected="OK")
        command(client, "GET", "name", expected="Owais")

        command(client, "DEL", "name", expected=1)
        command(client, "GET", "name", validator=lambda r: r is None)
        command(client, "GET", "missing", validator=lambda r: r is None)

        # -------------------------------
        # 2. Error handling
        # -------------------------------
        print("=== ERROR HANDLING TESTS ===\n")

        command(
            client, "HELLO",
            validator=lambda r: isinstance(r, str)
            and r.startswith("ERROR:")
        )

        command(
            client, "SET", "onlykey",
            validator=lambda r: isinstance(r, str)
            and "wrong number of arguments" in r
        )

        # -------------------------------
        # 3. EXISTS and KEYS
        # -------------------------------
        print("=== KEY MANAGEMENT TESTS ===\n")

        command(client, "SET", "language", "C++", expected="OK")
        command(client, "SET", "project", "Vaderis", expected="OK")

        command(client, "EXISTS", "name", expected=0)
        command(client, "EXISTS", "missing", expected=0)

        command(
            client, "EXISTS", "name", "language", "missing",
            expected=1
        )

        command(
            client, "KEYS", "*",
            validator=lambda r: isinstance(r, list)
            and "language" in r
            and "project" in r
        )

        command(client, "KEYS", "language", expected=["language"])
        command(client, "KEYS", "missing", expected=[])

        # -------------------------------
        # 4. Expiration and TTL
        # -------------------------------
        print("=== EXPIRATION TESTS ===\n")

        command(client, "SET", "temporary", "hello", expected="OK")
        command(client, "EXPIRE", "temporary", "5", expected=1)

        command(
            client, "TTL", "temporary",
            validator=lambda r: isinstance(r, int) and 0 <= r <= 5
        )

        command(client, "EXISTS", "temporary", expected=1)

        print("Waiting 6 seconds for key expiration...\n")
        time.sleep(6)

        command(client, "GET", "temporary", validator=lambda r: r is None)
        command(client, "TTL", "temporary", expected=-2)
        command(client, "EXISTS", "temporary", expected=0)
        command(client, "DEL", "temporary", expected=0)

        # -------------------------------
        # 5. MSET and MGET
        # -------------------------------
        print("=== MULTI-KEY COMMAND TESTS ===\n")

        command(
            client, "MSET",
            "user", "Owais",
            "language", "C++",
            "project", "Vaderis",
            expected="OK"
        )

        command(
            client, "MGET", "user", "language", "project",
            expected=["Owais", "C++", "Vaderis"]
        )

        command(
            client, "MGET", "user", "missing",
            expected=["Owais", None]
        )

        command(
            client, "MSET", "incomplete",
            validator=lambda r: isinstance(r, str)
            and r.startswith("ERROR:")
        )

        command(client, "GET", "user", expected="Owais")

        # -------------------------------
        # 6. Expiration edge cases
        # -------------------------------
        print("=== EXPIRATION EDGE CASES ===\n")

        command(client, "EXPIRE", "missing", "5", expected=0)
        command(client, "TTL", "missing", expected=-2)

        command(client, "SET", "persistent", "data", expected="OK")
        command(client, "TTL", "persistent", expected=-1)

        command(client, "EXPIRE", "persistent", "10", expected=1)
        command(client, "SET", "persistent", "updated", expected="OK")
        command(client, "TTL", "persistent", expected=-1)

        # -------------------------------
        # 7. INCR and DECR
        # -------------------------------
        print("=== NUMERIC COMMAND TESTS ===\n")

        command(client, "SET", "counter", "10", expected="OK")
        command(client, "INCR", "counter", expected=11)
        command(client, "DECR", "counter", expected=10)

        command(client, "INCR", "new_counter", expected=1)
        command(client, "DECR", "another_counter", expected=-1)

        command(client, "SET", "bad_counter", "hello", expected="OK")

        command(
            client, "INCR", "bad_counter",
            validator=lambda r: isinstance(r, str)
            and r.startswith("ERROR:")
        )

        command(client, "GET", "bad_counter", expected="hello")

        # -------------------------------
        # 8. Immediate expiration
        # -------------------------------
        command(client, "SET", "instant", "value", expected="OK")
        command(client, "EXPIRE", "instant", "0", expected=1)

        command(
            client, "GET", "instant",
            validator=lambda r: r is None
        )

        # -------------------------------
        # 9. APPEND
        # -------------------------------
        print("=== APPEND COMMAND TESTS ===\n")

        command(client, "SET", "append_name", "Hello", expected="OK")

        command(
            client, "APPEND", "append_name", " World",
            expected=11
        )

        command(
            client, "GET", "append_name",
            expected="Hello World"
        )

        # APPEND creates a key if it doesn't exist.
        command(
            client, "APPEND", "username", "Owais",
            expected=5
        )

        command(client, "GET", "username", expected="Owais")

        # Append another value.
        command(
            client, "APPEND", "append_name", "!",
            expected=12
        )

        command(
            client, "GET", "append_name",
            expected="Hello World!"
        )

        # Append an empty string.
        command(
            client, "APPEND", "append_name", "",
            expected=12
        )

        # Wrong number of arguments.
        command(
            client, "APPEND", "append_name",
            validator=lambda r: isinstance(r, str)
            and r.startswith("ERROR:")
        )

        # APPEND must preserve an existing expiration.
        command(client, "SET", "append_ttl", "Hello", expected="OK")
        command(client, "EXPIRE", "append_ttl", "30", expected=1)

        command(
            client, "APPEND", "append_ttl", " World",
            expected=11
        )

        command(
            client, "TTL", "append_ttl",
            validator=lambda r: isinstance(r, int)
            and 0 <= r <= 30
        )

        command(client, "GET", "append_ttl", expected="Hello World")

        # -------------------------------
        # 10. Invalid expiration value
        # -------------------------------
        print("=== INVALID EXPIRATION TESTS ===\n")

        command(
            client, "EXPIRE", "persistent", "abc",
            validator=lambda r: isinstance(r, str)
            and r.startswith("ERROR:")
        )

        # -------------------------------
        # 11. Extended string and key commands
        # -------------------------------
        print("=== EXTENDED COMMAND TESTS ===\n")

        command(client, "SET", "session", "active", "EX", "60", expected="OK")
        command(
            client, "TTL", "session",
            validator=lambda r: isinstance(r, int) and 55 <= r <= 60
        )
        command(client, "PERSIST", "session", expected=1)
        command(client, "TTL", "session", expected=-1)
        command(client, "SET", "session", "other", "NX",
                validator=lambda r: r is None)
        command(client, "SETNX", "session", "other", expected=0)
        command(client, "GETSET", "session", "renewed", expected="active")
        command(client, "STRLEN", "session", expected=7)
        command(client, "TYPE", "session", expected="string")
        command(client, "INCRBY", "visits", "10", expected=10)

        # Values with spaces, CRLF and non-ASCII text survive the round trip.
        command(client, "SET", "special", "a b\r\nc é", expected="OK")
        command(client, "GET", "special", expected="a b\r\nc é")

        # -------------------------------
        # 12. Lists, sets and hashes
        # -------------------------------
        print("=== DATA STRUCTURE TESTS ===\n")

        command(client, "RPUSH", "tasks", "build", "test", expected=2)
        command(client, "LPUSH", "tasks", "plan", expected=3)
        command(client, "LRANGE", "tasks", "0", "-1",
                expected=["plan", "build", "test"])
        command(client, "LPOP", "tasks", expected="plan")
        command(client, "LLEN", "tasks", expected=2)

        command(client, "SADD", "tags", "cpp", "db", "cpp", expected=2)
        command(client, "SISMEMBER", "tags", "db", expected=1)
        command(client, "SMEMBERS", "tags",
                validator=lambda r: sorted(r) == ["cpp", "db"])

        command(client, "HSET", "profile", "name", "Owais", "lang", "C++",
                expected=2)
        command(client, "HGET", "profile", "lang", expected="C++")
        command(client, "HGETALL", "profile",
                validator=lambda r: dict(zip(r[::2], r[1::2]))
                == {"name": "Owais", "lang": "C++"})

        command(
            client, "GET", "tasks",
            validator=lambda r: isinstance(r, str) and r.startswith("ERROR: WRONGTYPE")
        )

        # -------------------------------
        # 13. Cleanup
        # -------------------------------
        print("=== CLEANUP ===\n")

        command(client, "DEL", "persistent", expected=1)
        command(client, "DEL", "language", "project", expected=2)

        command(
            client, "DEL",
            "append_name", "username", "append_ttl",
            "user", "counter", "new_counter",
            "another_counter", "bad_counter",
            expected=8
        )

        command(
            client, "DEL",
            "session", "visits", "special", "tasks", "tags", "profile",
            expected=6
        )

    print("=" * 50)
    print("          ALL VADERIS TESTS PASSED")
    print("=" * 50)


def parse_arguments():
    parser = argparse.ArgumentParser(description="Vaderis smoke-test client")
    parser.add_argument("--host", default=os.environ.get("VADERIS_HOST", HOST))
    parser.add_argument("--port", type=int,
                        default=int(os.environ.get("VADERIS_PORT", PORT)))
    parser.add_argument("--password",
                        default=os.environ.get("VADERIS_PASSWORD", ""),
                        help="prefer the VADERIS_PASSWORD environment variable")
    return parser.parse_args()


if __name__ == "__main__":
    arguments = parse_arguments()
    HOST, PORT, PASSWORD = arguments.host, arguments.port, arguments.password

    try:
        run_tests()
    except (ConnectionError, OSError) as error:
        print(f"\n[CONNECTION ERROR] {error}")
        print(f"Make sure vaderis-server is running and reachable at {HOST}:{PORT}.")
        sys.exit(2)
    except AssertionError as error:
        print(f"\n[TEST FAILED] {error}")
        sys.exit(1)
