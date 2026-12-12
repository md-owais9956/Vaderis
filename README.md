# Vaderis

**A Redis-inspired, in-memory key-value database written from scratch in modern C++17.**

Vaderis is a learning project that implements the core of an in-memory database
end to end: a cross-platform TCP server, an incremental RESP protocol parser, a
concurrent storage engine with key expiration, strings, lists, sets and hashes,
crash-safe snapshot persistence, and the tests, benchmarks and container tooling
needed to deploy it.

> Vaderis is an independent educational project inspired by Redis. It is not
> affiliated with or endorsed by Redis, and it is **not** a drop-in replacement:
> it implements a documented subset of commands (see
> [Compatibility](#compatibility-and-limitations)).

---

## Contents

- [Highlights](#highlights)
- [Architecture](#architecture)
- [Technology stack](#technology-stack)
- [Building](#building)
- [Running](#running)
- [Docker](#docker)
- [Cloud deployment](#cloud-deployment)
- [Commands](#commands)
- [Protocol](#protocol)
- [Expiration](#expiration)
- [Persistence](#persistence)
- [Configuration](#configuration)
- [Security](#security)
- [Testing](#testing)
- [Performance](#performance)
- [Project structure](#project-structure)
- [Compatibility and limitations](#compatibility-and-limitations)
- [Roadmap](#roadmap)
- [License](#license)

---

## Highlights

- **Cross-platform networking.** One socket abstraction over Winsock2 (Windows)
  and POSIX sockets (Linux), with RAII for every handle, IPv4/IPv6, and
  `poll`/`WSAPoll`.
- **Concurrent clients.** Thread-per-connection server with a connection limit,
  idle timeouts and graceful shutdown. Every command is atomic, including
  multi-key commands such as `MSET`.
- **Real TCP stream handling.** A resumable RESP parser handles commands split
  across packets (down to one byte at a time), pipelined commands, binary data,
  and malformed or oversized input, all with bounded memory.
- **54 commands** across strings, lists, sets, hashes, keys, expiration,
  databases (`SELECT`), persistence and server administration.
- **Exact expiration.** Lazy expiry on access plus a background sweeper that
  uses a deadline-ordered index, so it touches only keys that have really
  expired.
- **Crash-safe persistence.** A binary snapshot format with a CRC-32 checksum,
  written with write → fsync → atomic rename. Corrupt files are detected and
  refused, never silently overwritten.
- **Security defaults.** Binds to localhost by default, optional password
  (`AUTH`, constant-time comparison), and a protected mode that refuses remote
  clients when no password is set.
- **Verified.** 73 C++ unit tests, 47 Python integration tests against the real
  binary, clean ThreadSanitizer and AddressSanitizer/UBSan runs, and builds with
  GCC 12, GCC 13 and Clang 22 (MinGW-w64).
- **Deployable.** Multi-stage Docker image (114 MB) running as a non-root user,
  with a health check, persistent volume, and a step-by-step
  [VPS deployment guide](docs/DEPLOYMENT.md).

---

## Architecture

The code is split into layers with one-way dependencies. The network layer moves
bytes and knows nothing about RESP; the protocol layer knows nothing about the
database; the storage engine knows nothing about sockets.

```mermaid
flowchart TB
    subgraph clients[Clients]
        py[test_client.py / redis-py]
        cli[vaderis-cli]
        bench[vaderis-benchmark]
    end

    subgraph server[vaderis-server process]
        direction TB
        app[Application<br/><small>wiring, lifecycle, signals</small>]
        net[network<br/><small>Socket, TcpListener, TcpServer<br/>thread per connection</small>]
        conn[server::RespConnection<br/><small>per-client glue + Session</small>]
        proto[protocol<br/><small>RespParser / RespWriter</small>]
        cmd[commands<br/><small>Dispatcher + CommandTable<br/>54 handlers</small>]
        db[database<br/><small>Database → Keyspace × N<br/>one mutex per keyspace</small>]
        sweep[ExpirationSweeper<br/><small>background thread</small>]
        persist[persistence<br/><small>SnapshotManager, CRC-32,<br/>atomic file writes</small>]
    end

    disk[(vaderis.vdb)]

    clients -- TCP / RESP2 --> net
    net -- bytes --> conn
    conn --> proto
    conn --> cmd
    cmd --> db
    cmd -- SAVE / INFO --> persist
    sweep --> db
    persist --> db
    persist <--> disk
    app -.creates.-> net & cmd & db & sweep & persist
```

### Life of a request

```mermaid
sequenceDiagram
    participant C as Client
    participant T as Client thread (TcpServer)
    participant P as RespParser
    participant D as Dispatcher
    participant K as Keyspace (locked)

    C->>T: TCP segment(s): *3\r\n$3\r\nSET\r\n...
    T->>P: feed(bytes)
    loop every complete command in the buffer (pipelining)
        P-->>T: Complete(args) / Incomplete / Error
        T->>D: execute(session, args)
        D->>D: lookup, arity check, AUTH check
        D->>K: lock DB, run handler (read: const view, write: mutable)
        K-->>D: result
        D-->>T: RESP reply appended to output buffer
    end
    T->>C: send all replies with one write
```

### Concurrency model

- **Thread per connection.** Each client gets a thread that waits for data with
  `poll` in 250 ms slices, parses, executes and replies. This keeps the code
  straightforward to follow, and blocking I/O cannot stall other clients (the
  original implementation served one client at a time). The cost is one thread
  per connection, so connections are capped by `max-clients` (default 256).
  An event loop (epoll/IOCP) would be needed for thousands of connections.
- **One mutex per logical database.** A command holds its database's lock for
  its whole execution, which makes every command atomic. Handlers are typed
  `ReadHandler(const Keyspace&)` or `WriteHandler(Keyspace&)`, so the compiler
  prevents read-only commands from modifying data.
- **Why not a reader/writer lock?** It was implemented and measured first. A
  `std::shared_mutex` was faster only for 100% reads. Under an 80/20 read/write
  mix it starved writers, cutting throughput about 3× and inflating p99 latency
  about 5×. See [Performance](#performance).
- **Background threads:** the acceptor (main thread), the expiration sweeper,
  and the auto-save timer. All three are stopped and joined on shutdown.
- **Graceful shutdown.** SIGINT/SIGTERM (CTRL+C/CTRL+BREAK on Windows) or
  `SHUTDOWN`: stop accepting, wake and join every client thread, stop the
  sweeper, write the final snapshot, exit 0.

### Storage engine

| Type | Representation | Notes |
|---|---|---|
| String | `std::string` | binary safe |
| List | `std::deque<std::string>` | O(1) push/pop at both ends, O(1) index |
| Set | `std::unordered_set<std::string>` | average O(1) add/remove/member |
| Hash | `std::unordered_map<std::string, std::string>` | average O(1) field access |

A `Keyspace` is an `std::unordered_map<std::string, Entry>`, where an `Entry`
holds a `std::variant` of the four types and an absolute expiry time, plus an
ordered `std::set<(deadline, key)>` expiry index. Empty lists, sets and hashes
are deleted automatically, as in Redis.

---

## Technology stack

| Area | Choice |
|---|---|
| Language | C++17 (standard library only; no third-party dependencies) |
| Build | CMake ≥ 3.16, any generator (Ninja, Make, Visual Studio) |
| Networking | Winsock2 on Windows, POSIX sockets on Linux |
| Protocol | RESP2 (plus inline commands) |
| Tests | Built-in C++ unit-test harness + Python 3 `unittest` (stdlib only), run by CTest |
| Tooling | Docker (multi-stage), Docker Compose, GitHub Actions, systemd unit |

C++17 was chosen deliberately: it provides everything this project needs
(`std::variant`, `std::optional`, `std::string_view`, `std::filesystem`,
`if constexpr`) and builds with older toolchains. C++20 would not change the
design.

---

## Building

### Linux

```bash
sudo apt-get install -y g++ cmake ninja-build python3      # GCC 9+ or Clang 10+
git clone https://github.com/md-owais9956/Vaderis.git
cd Vaderis
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Or simply `scripts/build.sh`. Binaries: `build/vaderis-server`, `build/vaderis-cli`,
`build/vaderis-benchmark`, `build/vaderis-unit-tests`.

### Windows

Requirements: CMake and **one** of these compilers:

- Visual Studio 2019/2022 (or the free "Build Tools") with the *Desktop
  development with C++* workload, or
- MinGW-w64 GCC 9+ (for example from MSYS2: `pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake`).

```powershell
git clone https://github.com/md-owais9956/Vaderis.git
cd Vaderis
cmake -S . -B build
cmake --build build --config Release
```

Or `powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Test`.

> The old **MinGW.org GCC 6.3** toolchain (`C:\MinGW`) cannot build Vaderis: it
> predates C++17 `std::filesystem` and has no `std::thread` support. Use MSVC or
> MinGW-w64.

CMake options: `-DVADERIS_BUILD_TESTS=OFF`, `-DVADERIS_BUILD_BENCHMARKS=OFF`,
`-DVADERIS_WARNINGS_AS_ERRORS=ON`, `-DVADERIS_STATIC_RUNTIME=ON` (MinGW/GCC).

---

## Running

```bash
./build/vaderis-server                       # 127.0.0.1:6379, snapshot ./vaderis.vdb
./build/vaderis-server --port 7000 --persistence no
./build/vaderis-server config/vaderis.conf   # with a config file
./build/vaderis-server --help                # every setting
```

Talk to it with the bundled CLI, the Python smoke test, `redis-cli`, or any
RESP2 client:

```console
$ ./build/vaderis-cli SET greeting "hello world"
OK
$ ./build/vaderis-cli                        # interactive mode
127.0.0.1:6379> RPUSH queue a b c
(integer) 3
127.0.0.1:6379> LRANGE queue 0 -1
1) "a"
2) "b"
3) "c"

$ python test_client.py                      # 91 checks against a running server
```

Stop the server with **Ctrl+C** or the `SHUTDOWN` command. It saves a snapshot
on the way out.

---

## Docker

```bash
docker build -t vaderis .                                       # builds and runs unit tests
docker run -d --name vaderis -p 127.0.0.1:6379:6379 \
    -e VADERIS_PASSWORD="$(openssl rand -hex 32)" \
    -v vaderis-data:/data vaderis
docker ps                                                       # STATUS shows (healthy)
```

With Compose (recommended):

```bash
cp .env.example .env        # set VADERIS_PASSWORD; compose refuses to start without it
docker compose up -d --build
docker compose exec vaderis vaderis-cli PING
```

The image is built in two stages: the first compiles (`-Werror`) and runs the
unit tests, and the second is a slim Debian runtime with only the binaries. The
container runs as an unprivileged user with a read-only root filesystem, writes
only to the `/data` volume, reports health via `vaderis-cli --health`, and shuts
down gracefully on `docker stop`, writing a final snapshot.

## Cloud deployment

Vaderis is a raw TCP service, so it needs a host that accepts arbitrary TCP
connections (a VPS, or a PaaS with TCP support); HTTP-only hosting will not
work. **[docs/DEPLOYMENT.md](docs/DEPLOYMENT.md)** is a complete guide for an
Ubuntu VPS. It covers installing Docker, firewall rules (including the
"Docker bypasses UFW" pitfall), SSH-tunnel versus IP-restricted public access,
health checks, backups, upgrades, a reference for every environment variable,
and testing from another machine with Python.

---

## Commands

All command names are case-insensitive. Errors follow Redis conventions
(`ERR ...`, `WRONGTYPE ...`, `NOAUTH ...`).

### Strings

| Command | Description |
|---|---|
| `SET key value [NX\|XX] [EX s\|PX ms\|KEEPTTL]` | Store a string. Plain `SET` clears any TTL. `NX`/`XX`: only if absent/present (returns nil otherwise). |
| `GET key` | Value, or nil. `WRONGTYPE` for non-strings. |
| `SETNX key value` | Set only if absent. `1` / `0`. |
| `GETSET key value` | Set and return the old value (clears the TTL). |
| `MSET key value [key value ...]` | Atomically set several keys. |
| `MGET key [key ...]` | Array of values (nil for missing or non-string keys). |
| `APPEND key value` | Append; creates the key; keeps the TTL. Returns the new length. |
| `STRLEN key` | Length in bytes (0 if missing). |
| `INCR` / `DECR key` | ±1 on a 64-bit integer string; keeps the TTL; overflow-checked. |
| `INCRBY` / `DECRBY key n` | Add / subtract `n`. |

### Keys and expiration

| Command | Description |
|---|---|
| `DEL key [key ...]` | Number of keys removed. |
| `EXISTS key [key ...]` | Number of existing keys (repeats count again). |
| `KEYS pattern` | Glob match: `*`, `?`, `[abc]`, `[^a]`, `[a-z]`, `\x`. O(N): avoid on large datasets. |
| `TYPE key` | `string`, `list`, `set`, `hash` or `none`. |
| `EXPIRE key seconds` / `PEXPIRE key ms` | Set a TTL (≤ 0 deletes the key). `1` if set, `0` if the key is missing. |
| `TTL key` / `PTTL key` | Remaining time; `-1` no TTL, `-2` missing. |
| `PERSIST key` | Remove the TTL. `1` if one was removed. |

### Lists

| Command | Description |
|---|---|
| `LPUSH` / `RPUSH key element [element ...]` | Push to head / tail; returns the length. |
| `LPOP` / `RPOP key [count]` | Pop one (bulk) or `count` (array). |
| `LLEN key` | Length. |
| `LRANGE key start stop` | Inclusive range; negative indexes count from the end. |
| `LINDEX key index` | Element or nil. |
| `LSET key index element` | Replace an element. |

### Sets

| Command | Description |
|---|---|
| `SADD key member [member ...]` | Number of new members. |
| `SREM key member [member ...]` | Number removed. |
| `SMEMBERS key` | All members (unordered). |
| `SISMEMBER key member` | `1` / `0`. |
| `SCARD key` | Cardinality. |

### Hashes

| Command | Description |
|---|---|
| `HSET key field value [field value ...]` | Number of new fields. |
| `HGET key field` | Value or nil. |
| `HDEL key field [field ...]` | Number removed. |
| `HEXISTS key field` | `1` / `0`. |
| `HGETALL key` | Flat array: field, value, ... |
| `HLEN` / `HKEYS` / `HVALS key` | Field count / names / values. |

### Server and connection

| Command | Description |
|---|---|
| `PING [message]` / `ECHO message` | Liveness check. |
| `AUTH [default] password` | Authenticate the connection. |
| `SELECT index` | Switch logical database (0–15 by default, per connection). |
| `DBSIZE` | Keys in the current database. |
| `FLUSHDB` / `FLUSHALL` | Delete the current / every database. |
| `INFO [section]` | `server`, `clients`, `persistence`, `stats`, `keyspace`. |
| `SAVE` / `LASTSAVE` | Write a snapshot now / Unix time of the last snapshot. |
| `SHUTDOWN [SAVE\|NOSAVE]` | Graceful shutdown (replies `OK`, then stops). |
| `QUIT` | Close the connection. |

### Example session

```text
> SET session:42 active EX 60        OK
> TTL session:42                     (integer) 60
> HSET user:1 name Owais lang C++    (integer) 2
> HGET user:1 lang                   "C++"
> LPUSH user:1 x                     (error) WRONGTYPE Operation against a key holding the wrong kind of value
> INCR visits                        (integer) 1
> KEYS user:*                        1) "user:1"
> MSET name Owais language C++       OK
> MGET name language missing         1) "Owais"  2) "C++"  3) (nil)
```

`MGET` returns values in the same order as the requested keys, with a nil bulk
string for each key that is missing (or does not hold a string).

---

## Protocol

Vaderis speaks **RESP2**, the Redis serialization protocol. Requests are arrays
of bulk strings:

```text
*3\r\n$3\r\nSET\r\n$4\r\nname\r\n$5\r\nOwais\r\n
```

| Reply type | Encoding | Example |
|---|---|---|
| Simple string | `+OK\r\n` | `SET` |
| Error | `-ERR message\r\n` | wrong arguments |
| Integer | `:42\r\n` | `INCR`, `DEL` |
| Bulk string | `$5\r\nOwais\r\n` | `GET` |
| Null bulk | `$-1\r\n` | `GET missing` |
| Array | `*2\r\n...` | `MGET`, `LRANGE` |
| Null array | `*-1\r\n` | `LPOP missing 2` |

How the parser (`src/protocol/resp_parser.cpp`) behaves:

- **Streaming and resumable.** TCP is a byte stream, so one read may contain
  half a command, or ten commands. The parser keeps its position and
  already-decoded arguments between reads, so every byte is examined once, even
  when a 10 MB value arrives in thousands of segments.
- **Pipelining.** All complete commands in the buffer are executed in order,
  and their replies are sent with a single `send`.
- **Binary safe.** Bulk lengths are byte counts, so values may contain `\r\n`,
  NUL bytes or UTF-8.
- **Bounded memory.** Declared lengths are checked against `max-bulk-bytes` and
  `max-request-bytes` *before* any data is buffered, and nothing is
  pre-allocated from untrusted lengths. A client claiming a 1 GB argument is
  rejected immediately.
- **Strict validation.** Lengths must be plain decimal integers (no `+`, spaces
  or overflow), and header lines must be short and CRLF-terminated. On a
  framing error the server replies `-ERR Protocol error: ...` and closes the
  connection, because the stream position can no longer be trusted (Redis
  does the same).
- **Inline commands.** Plain `PING\r\n` lines (from telnet/netcat) also work.
  Arguments are split on whitespace, without quote handling.
- Replies never contain raw CR/LF in simple strings or errors, so echoed client
  input cannot break framing.

---

## Expiration

- Deadlines are absolute Unix-epoch milliseconds, so they survive restarts in
  snapshots.
- **Lazy expiration.** Every lookup checks the deadline. Read commands hide
  expired keys, and write commands delete them on access.
- **Active expiration.** A background thread runs every
  `expire-sweep-interval-ms` (100 ms). It walks the deadline-ordered index,
  deleting up to 2,000 keys per database per batch and releasing the lock
  between batches, so it reclaims memory from keys nobody reads again without
  long pauses.
- Semantics follow Redis: `SET`/`GETSET`/`MSET` clear a TTL; `APPEND`, `INCR*`,
  `LPUSH`, `HSET` and other in-place modifications keep it; `EXPIRE k 0` (or a
  negative value) deletes the key; and `TTL` rounds to the nearest second.
- `TTL` (and `PTTL`, in milliseconds) returns:
  - a non-negative integer when the key has an expiration;
  - `-1` when the key exists without an expiration;
  - `-2` when the key is missing or has already expired.

## Persistence

Vaderis writes **point-in-time snapshots** to a binary file (`.vdb`):

```text
"VADERIS\0" | u16 version | { 0xFE u32 db u64 count { u8 type, i64 expireAt, key, payload }* }* | 0xFF | u32 CRC-32
```

```mermaid
flowchart LR
    A[SAVE / timer / shutdown] --> B[serialize each DB<br/>under its lock]
    B --> C[write vaderis.vdb.tmp]
    C --> D[fflush + fsync]
    D --> E[atomic rename over vaderis.vdb]
    E --> F[fsync directory]
    C -. any failure .-> G[delete .tmp<br/>previous snapshot untouched]
```

- **When snapshots are written:** the `SAVE` command; every `save-interval`
  seconds if there were at least `save-min-changes` writes; and on graceful
  shutdown.
- **Start-up.** The snapshot is fully decoded and verified (checksum,
  bounds-checked lengths, known types, no duplicates) into staging memory
  before anything is installed. Keys that expired while the server was down are
  dropped.
- **Corruption** (bit flips, truncation, wrong file) is detected, and the
  server **refuses to start** (exit code 2) instead of starting empty and later
  overwriting the only copy. Unit tests flip every single byte of a snapshot
  and truncate it at many offsets to verify this.

**Limitations, stated honestly:**

- Durability is periodic. Writes since the last snapshot are lost on a crash or
  `kill -9`. There is no append-only log.
- `SAVE` serializes while holding each database's lock in turn, so clients of
  that database wait during the save. The snapshot is consistent per database,
  not across databases. Saving needs extra memory about the size of the data.
  Redis avoids both with `fork()`; Vaderis does not, to stay portable to
  Windows.
- The format is Vaderis-specific and not compatible with Redis RDB files.

---

## Configuration

Settings come from defaults, then an optional config file
([`config/vaderis.conf`](config/vaderis.conf)), then `VADERIS_*` environment
variables, then command-line flags (`--setting value`). Later sources win.

| Setting | Env variable | Default |
|---|---|---|
| `bind` | `VADERIS_BIND` | `127.0.0.1` |
| `port` | `VADERIS_PORT` | `6379` |
| `requirepass` | `VADERIS_PASSWORD` | *(none)* |
| `requirepass-file` | `VADERIS_PASSWORD_FILE` | *(none)* |
| `protected-mode` | `VADERIS_PROTECTED_MODE` | `yes` |
| `max-clients` | `VADERIS_MAX_CLIENTS` | `256` |
| `timeout` | `VADERIS_TIMEOUT` | `0` (never) |
| `databases` | `VADERIS_DATABASES` | `16` |
| `persistence` | `VADERIS_PERSISTENCE` | `yes` |
| `snapshot-path` | `VADERIS_SNAPSHOT_PATH` | `vaderis.vdb` |
| `save-interval` | `VADERIS_SAVE_INTERVAL` | `300` s |
| `save-min-changes` | `VADERIS_SAVE_MIN_CHANGES` | `1` |
| `save-on-shutdown` | `VADERIS_SAVE_ON_SHUTDOWN` | `yes` |
| `max-bulk-bytes` | `VADERIS_MAX_BULK_BYTES` | `16mb` |
| `max-request-bytes` | `VADERIS_MAX_REQUEST_BYTES` | `64mb` |
| `expire-sweep-interval-ms` | `VADERIS_EXPIRE_SWEEP_INTERVAL_MS` | `100` |
| `log-level` | `VADERIS_LOG_LEVEL` | `info` |

Invalid values stop the server at start-up with a clear message (exit code 64).
Detailed explanations are in the
[deployment guide](docs/DEPLOYMENT.md#9-configuration-reference).

## Security

- **Default bind is `127.0.0.1`.** Nothing is exposed unless you ask for it.
- **`AUTH`.** With a password set, every command except `AUTH`/`QUIT` returns
  `NOAUTH` until the connection authenticates. The password comes from the
  environment or a file, never from source code, and is compared in constant
  time.
- **Protected mode** (on by default). If no password is set, clients from
  non-loopback addresses are refused with `-DENIED`, so an accidentally exposed
  port fails closed.
- **Resource limits:** maximum argument and command sizes, `max-clients`, and
  idle timeouts.
- **No TLS.** Traffic, including the password, is plain text. Use an SSH tunnel
  or VPN for remote access, or restrict the port to known IPs with a firewall,
  and do not store sensitive data. See [docs/DEPLOYMENT.md](docs/DEPLOYMENT.md).
- No per-user ACLs, no `AUTH` rate limiting, and `FLUSHALL`/`SHUTDOWN` are
  available to any authenticated client.

---

## Testing

```bash
ctest --test-dir build --output-on-failure        # everything
ctest --test-dir build -L unit                    # C++ unit tests only
ctest --test-dir build -L integration             # Python integration tests only
python test_client.py --host HOST --port PORT     # smoke test against any running server
```

| Suite | What it covers |
|---|---|
| **C++ unit tests** (`tests/unit`, 73 tests) | RESP parsing (pipelining, byte-by-byte splits, binary and UTF-8 data, every malformed-input class, size limits), the glob matcher (including a pathological backtracking pattern), keyspace expiry semantics with a fake clock, thread-safety of `Database` under 8 writer threads, every command through the real dispatcher (arguments, missing keys, wrong types, overflow, TTL rules), snapshot round-trips, every-byte corruption and truncation detection, the atomic-write failure path, and configuration parsing. |
| **Python integration tests** (`tests/integration`, 47 tests) | The real server binary on a random port: pipelining over TCP, slow and fragmented sends, 5 MB values, binary keys, malformed requests (error and disconnect), size limits, `AUTH`, per-connection `SELECT`, 32 threads × 300 `INCR` (atomicity), torn-read detection for `MSET`/`MGET`, 100 simultaneous connections, `max-clients` rejection and recovery, idle timeouts, real-time expiry and background sweeping, persistence across restarts (`SAVE`, shutdown save, periodic save, `SHUTDOWN SAVE/NOSAVE`), refusal of corrupt or truncated snapshots, graceful SIGTERM/CTRL+BREAK shutdown with idle clients connected, reconnection after a restart, port-in-use handling, and `vaderis-cli --health`. |
| **Smoke test** (`test_client.py`, 91 checks) | The original end-to-end script, extended. Works against local, Docker or remote servers (`--host`, `--port`, `VADERIS_PASSWORD`). Exits non-zero on failure. |

Verification performed for this release:

- **Linux** (GCC 13, WSL2 Ubuntu 24.04): all suites pass. They also pass under
  **ThreadSanitizer** and **AddressSanitizer + UndefinedBehaviorSanitizer**
  (with leak detection), with zero reports.
- **Windows** (Clang 22 / MinGW-w64, native Winsock): all suites pass.
- **Docker** (Debian 12, GCC 12): the image builds with `-Werror`, the unit
  tests run inside the build, the container becomes healthy, `test_client.py`
  passes through the published port with `AUTH`, protected mode refuses an
  unauthenticated remote client, and data survives `docker restart` with its
  TTL intact.
- **Client compatibility:** `redis-py` 8.2 works (`protocol=2`), including
  pipelines, `INFO` and authentication errors.
- GitHub Actions ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)) runs
  Linux, sanitizer, **Windows/MSVC** and Docker jobs on every push. The MSVC job
  had not yet run when this README was written; check the Actions tab for its
  status.

The integration tests are self-contained (Python standard library only). Point
them at a specific binary with `VADERIS_SERVER_BIN=/path/to/vaderis-server`.

---

## Performance

```bash
scripts/benchmark.sh -c 50 -n 200000          # starts a throwaway server and benchmarks it
./build/vaderis-benchmark -h HOST -p PORT -a PASSWORD -c 50 -n 200000 -t set,get,del,mixed
```

`vaderis-benchmark` opens `-c` connections, each on its own thread, and sends
requests **without pipelining**: each request waits for its reply, so latency
is the full round trip. It reports throughput and p50/p95/p99/max latency for
SET, GET, DEL (pre-created distinct keys) and MIXED (80% GET / 20% SET on random
keys).

**Measured results.** Two consecutive runs, shown as *run 1 / run 2*.
Environment: Release build, WSL2 Ubuntu 24.04 on an Intel Core i5-12500H
(16 threads), server and benchmark on the same machine over loopback, 32-byte
values, 10,000-key keyspace, persistence off.

| Workload | 1 client: ops/s | 1 client: p99 | 50 clients: ops/s | 50 clients: p99 |
|---|---|---|---|---|
| SET | 20,760 / 26,312 | 0.17 / 0.10 ms | 474,637 / 498,414 | 0.41 / 0.41 ms |
| GET | 23,546 / 24,838 | 0.13 / 0.16 ms | 405,979 / 437,180 | 0.77 / 0.62 ms |
| DEL | 25,617 / 26,109 | 0.11 / 0.10 ms | 343,227 / 373,019 | 0.81 / 0.68 ms |
| MIXED 80/20 | 25,043 / 24,501 | 0.11 / 0.13 ms | 439,317 / 380,970 | 0.45 / 0.55 ms |

**Locking experiment that shaped the design** (50 clients, two runs each):

| Database lock | MIXED ops/s | MIXED p99 | GET ops/s |
|---|---|---|---|
| `std::shared_mutex`, readers share | 78,041 / 78,011 | 9.3 / 9.5 ms | 389,496 / 331,458 |
| exclusive lock for every command | 208,999 / 246,396 | 1.9 / 1.8 ms | 165,110 / 271,186 |
| **`std::mutex` (current)** | 439,317 / 380,970 | 0.45 / 0.55 ms | 405,979 / 437,180 |

Shared read locks help only when there are no writes. With even 20% writes, the
reader-preferring rwlock produced writer convoys. Because commands take
microseconds, short exclusive critical sections are faster.

Take these numbers as indicative only. They come from a laptop running a
virtualized Linux, and runs vary by about ±10–20%. The single-client numbers
mostly measure loopback round-trip time. Because the server and the benchmark
share the CPU, this is not a comparison with Redis or any other server.

---

## Project structure

```text
Vaderis/
├── CMakeLists.txt              build: core library, server, cli, benchmark, tests
├── Dockerfile                  multi-stage build → slim non-root runtime
├── docker-compose.yml          service + persistent volume + health check
├── .env.example                deployment variables (copy to .env)
├── config/vaderis.conf         example config file
├── include/                    public headers, one folder per layer
│   ├── core/                   config, logger, stats, time, shutdown signal
│   ├── network/                Socket / TcpListener / TcpServer (Winsock + POSIX)
│   ├── protocol/               RespParser, RespWriter, RespReplyReader (client side)
│   ├── database/               Value types, Keyspace, Database, ExpirationSweeper, glob
│   ├── commands/               CommandTable, Dispatcher, Session, CommandContext
│   ├── persistence/            snapshot format, CRC-32, atomic file I/O, SnapshotManager
│   └── server/                 RespConnection (glue), Application (wiring)
├── src/                        implementations (same layout) + main.cpp
│   ├── commands/               key / string / list / set / hash / server commands
│   └── tools/vaderis_cli.cpp   command-line client and health check
├── benchmarks/                 vaderis-benchmark
├── tests/
│   ├── unit/                   C++ unit tests + minimal test harness
│   └── integration/            Python tests against the real binary
├── scripts/                    build / test / benchmark helpers (bash + PowerShell)
├── deploy/vaderis.service      systemd unit for non-Docker hosts
├── docs/DEPLOYMENT.md          VPS deployment guide
├── .github/workflows/ci.yml    Linux, sanitizers, Windows (MSVC), Docker
└── test_client.py              end-to-end smoke test (local or remote)
```

---

## Compatibility and limitations

- **Protocol:** RESP2 only. `HELLO`/RESP3 is not supported. Clients that try it
  (such as redis-py) fall back to RESP2; pass `protocol=2` to skip the attempt.
- **Not implemented:** transactions (`MULTI`/`EXEC`), pub/sub, Lua scripting,
  blocking commands (`BLPOP`), streams, sorted sets, `SCAN`, `RENAME`,
  replication, clustering, ACL users, eviction policies and memory limits
  (`maxmemory`), an append-only file, and TLS.
- `KEYS` is O(N) and blocks its database while it runs. `INFO` has no memory
  section.
- Thread-per-connection is designed for hundreds of clients, not tens of
  thousands.
- TTLs follow the wall clock. Changing the system time changes when keys expire.
- `SHUTDOWN` replies `OK` before the final snapshot is written; a failed final
  save is logged and makes the process exit with code 1.
- Inline commands do not support quoting.

## Roadmap

- Event-driven I/O (epoll / IOCP) for many thousands of connections
- Append-only log for per-command durability, and background snapshots
- Sorted sets, `SCAN` cursors, `RENAME`, `MULTI`/`EXEC`
- `maxmemory` with LRU eviction
- TLS via a proxy recipe or native OpenSSL support
- Prometheus-style metrics endpoint

## Contributing

Vaderis is a learning project, and feedback, bug reports, and contributions are
welcome.

1. Fork the repository.
2. Create a feature branch.
3. Implement and test your changes: run `ctest` (and ideally the sanitizer
   builds in CI) and add tests for new behaviour.
4. Submit a pull request describing the changes.

## License

MIT; see [LICENSE](LICENSE).

---

**Built to explore database internals, networking, and systems programming one feature at a time.**
