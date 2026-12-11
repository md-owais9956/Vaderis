# Deploying Vaderis

This guide deploys Vaderis on a Linux VPS with Docker and makes it reachable
from your own machine, safely. Every command is meant to be run as written;
replace values in `<ANGLE_BRACKETS>`.

> **Read this first: security model.** Vaderis speaks plain-text RESP over TCP.
> It has a password (`AUTH`) but **no TLS encryption**: anyone who can observe
> the network path can read the password and your data. For a public demo:
>
> 1. Always set a strong password (Docker Compose refuses to start without one).
> 2. Prefer an **SSH tunnel** (Option A below) so the port is never public.
> 3. If you must expose the port (Option B), allow only your own IP address with a
>    **cloud firewall**, and never store anything sensitive in Vaderis.

---

## Contents

1. [Choosing a host](#1-choosing-a-host)
2. [Prepare the server](#2-prepare-the-server)
3. [Install Docker](#3-install-docker)
4. [Get Vaderis and configure it](#4-get-vaderis-and-configure-it)
5. [Choose how clients reach it](#5-choose-how-clients-reach-it)
6. [Start, check health, view logs](#6-start-check-health-view-logs)
7. [Test from another machine with Python](#7-test-from-another-machine-with-python)
8. [Persistence, backups and upgrades](#8-persistence-backups-and-upgrades)
9. [Configuration reference](#9-configuration-reference)
10. [Running without Docker (systemd)](#10-running-without-docker-systemd)
11. [Troubleshooting](#11-troubleshooting)
12. [Deployment checklist](#12-deployment-checklist)

---

## 1. Choosing a host

Vaderis is a **raw TCP service**, not a website. It needs a host that accepts
arbitrary inbound TCP connections on a port you choose.

| Works | Why |
|---|---|
| Any Linux VPS (Hetzner, DigitalOcean, Linode/Akamai, Vultr, AWS EC2/Lightsail, Oracle Cloud, ...) | You control the machine, the ports and the firewall. **This guide assumes a VPS.** |
| PaaS with raw TCP support (for example Fly.io services or Railway TCP proxy) | Possible, but platform-specific; check the provider's current TCP and volume documentation. |

| Does not work | Why |
|---|---|
| HTTP-only hosting (Vercel, Netlify, GitHub Pages, typical "web service" tiers) | Only HTTP(S) requests reach your app; a RESP client cannot connect. |

Sizing: data lives in RAM, and a snapshot briefly needs extra memory roughly
equal to the data size. The smallest VPS (1 vCPU, 1 GB RAM) is enough for demos.
The steps below were written for **Ubuntu 24.04 LTS**; Debian 12 is identical.

---

## 2. Prepare the server

In the provider's dashboard create the VPS with your **SSH public key**, and note
its public IP address (`<SERVER_IP>`). Find your own public IP (`<YOUR_IP>`) with
`curl -4 https://ifconfig.me` from your laptop.

**Cloud firewall (do this now, in the provider dashboard):** allow inbound
TCP 22 from `<YOUR_IP>`, and, only if you will use Option B, inbound TCP 6379
from `<YOUR_IP>`. Deny everything else. A cloud firewall sits in front of the
machine, so it also protects ports published by Docker (see the UFW warning in
step 5).

Log in and create a non-root user:

```bash
ssh root@<SERVER_IP>

adduser deploy                      # choose a password when prompted
usermod -aG sudo deploy
rsync --archive --chown=deploy:deploy ~/.ssh /home/deploy   # copy your SSH key
exit

ssh deploy@<SERVER_IP>
sudo apt-get update && sudo apt-get upgrade -y
sudo apt-get install -y git curl ca-certificates openssl ufw
```

Optional but recommended: disable password SSH logins once key login works.

```bash
sudo sed -i 's/^#\?PasswordAuthentication .*/PasswordAuthentication no/' /etc/ssh/sshd_config
sudo systemctl restart ssh
```

Host firewall (UFW) for SSH:

```bash
sudo ufw default deny incoming
sudo ufw default allow outgoing
sudo ufw allow OpenSSH
sudo ufw enable
sudo ufw status verbose
```

---

## 3. Install Docker

Docker Engine and the Compose plugin from Docker's official repository:

```bash
sudo install -m 0755 -d /etc/apt/keyrings
sudo curl -fsSL https://download.docker.com/linux/ubuntu/gpg -o /etc/apt/keyrings/docker.asc
sudo chmod a+r /etc/apt/keyrings/docker.asc
echo "deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/docker.asc] \
https://download.docker.com/linux/ubuntu $(. /etc/os-release && echo "$VERSION_CODENAME") stable" \
  | sudo tee /etc/apt/sources.list.d/docker.list > /dev/null
sudo apt-get update
sudo apt-get install -y docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin

sudo usermod -aG docker "$USER"
exit                                  # log out and back in so the group applies
ssh deploy@<SERVER_IP>
docker run --rm hello-world           # verifies Docker works
docker compose version
```

(On Debian replace `ubuntu` with `debian` in the two URLs.)

---

## 4. Get Vaderis and configure it

```bash
git clone https://github.com/md-owais9956/Vaderis.git
cd Vaderis
```

Create the environment file with a strong random password:

```bash
cp .env.example .env
chmod 600 .env
sed -i "s|^VADERIS_PASSWORD=.*|VADERIS_PASSWORD=$(openssl rand -hex 32)|" .env
grep VADERIS_PASSWORD .env            # copy this value into your password manager
```

`.env` is ignored by git and by the Docker build context; never commit it.

---

## 5. Choose how clients reach it

### Option A: SSH tunnel (recommended, nothing exposed publicly)

Keep the default `VADERIS_PUBLISH_ADDRESS=127.0.0.1` in `.env`. The port is
then reachable only from the server itself. Your laptop reaches it through SSH,
which also encrypts the traffic:

```bash
# on your laptop, keep this running in its own terminal
ssh -N -L 6379:127.0.0.1:6379 deploy@<SERVER_IP>
```

Clients on your laptop now connect to `127.0.0.1:6379`.

### Option B: public port restricted to your IP

1. In `.env` set:

   ```bash
   VADERIS_PUBLISH_ADDRESS=0.0.0.0
   ```

2. Make sure the **cloud firewall** allows TCP 6379 only from `<YOUR_IP>` (step 2).

3. **Important: Docker bypasses UFW.** Ports published with `ports:` are routed
   by Docker's own iptables rules *before* UFW sees them, so
   `ufw allow from <YOUR_IP> to any port 6379` alone does **not** block anyone
   else. If your provider has no cloud firewall, add the restriction to Docker's
   `DOCKER-USER` chain instead:

   ```bash
   # drop everyone, then insert an allow rule above it (rules are evaluated top-down)
   sudo iptables -I DOCKER-USER -p tcp -m conntrack --ctorigdstport 6379 --ctdir ORIGINAL -j DROP
   sudo iptables -I DOCKER-USER -p tcp -m conntrack --ctorigdstport 6379 --ctdir ORIGINAL -s <YOUR_IP> -j ACCEPT
   sudo iptables -L DOCKER-USER -n --line-numbers

   # keep the rules across reboots
   sudo apt-get install -y iptables-persistent
   sudo netfilter-persistent save
   ```

   If your IP changes, update the ACCEPT rule (or the cloud firewall).

Inside the container Vaderis listens on `0.0.0.0:6379` (`VADERIS_BIND`); this is
required for Docker port forwarding and does not by itself expose anything.
Without a password, **protected mode** makes Vaderis refuse every non-loopback
client with a `-DENIED` error, so a misconfiguration fails closed.

---

## 6. Start, check health, view logs

```bash
docker compose up -d --build          # builds the image (runs unit tests) and starts it
docker compose ps                     # wait for STATUS "(healthy)"
docker compose logs -f vaderis        # Ctrl+C to stop following
```

Expected log lines:

```text
[INFO] no snapshot at '/data/vaderis.vdb', starting with an empty database
[INFO] listening on a non-loopback address with AUTH enabled. Traffic is not encrypted: ...
[INFO] Vaderis 1.0.0 ready: listening on 0.0.0.0:6379 (max-clients 256, databases 16, AUTH on)
```

Test on the server itself (the container already knows the password):

```bash
docker compose exec vaderis vaderis-cli PING            # -> PONG
docker compose exec vaderis vaderis-cli INFO server
```

**Health check:** the image's `HEALTHCHECK` runs `vaderis-cli --health` every
15 s (PING must return PONG). `docker compose ps` shows the result, and
`restart: unless-stopped` restarts the server if it exits.

**Graceful shutdown:** `docker compose stop` (or `down`, a reboot, or an upgrade)
sends SIGTERM. Vaderis stops accepting connections, disconnects clients, writes
a final snapshot and exits with code 0. `stop_grace_period: 30s` gives it time
before Docker would force-kill it.

---

## 7. Test from another machine with Python

You need Python 3 and a copy of this repository (for `test_client.py`) on your
laptop.

**Connectivity first** (Option B only; with Option A use 127.0.0.1 while the tunnel runs):

```bash
nc -vz <SERVER_IP> 6379               # macOS/Linux
```
```powershell
Test-NetConnection <SERVER_IP> -Port 6379   # Windows PowerShell
```

**Full smoke test** with the existing client (it writes and then deletes its own
test keys, and needs about 10 seconds because it waits for a key to expire):

```bash
# macOS / Linux
export VADERIS_PASSWORD='<PASSWORD_FROM_.env>'
python3 test_client.py --host <SERVER_IP> --port 6379        # Option A: --host 127.0.0.1
```
```powershell
# Windows PowerShell
$env:VADERIS_PASSWORD = '<PASSWORD_FROM_.env>'
py test_client.py --host <SERVER_IP> --port 6379
```

The script ends with `ALL VADERIS TESTS PASSED` and exit code 0. Passing the
password through the environment keeps it out of your shell history and `ps`.

**Minimal Python client (standard library only):**

```python
import os, socket

def command(sock, *args):
    payload = f"*{len(args)}\r\n"
    for arg in args:
        data = str(arg).encode()
        payload += f"${len(data)}\r\n" + data.decode() + "\r\n"
    sock.sendall(payload.encode())
    return sock.recv(65536).decode()   # fine for short demo replies

with socket.create_connection(("<SERVER_IP>", 6379), timeout=5) as s:
    print(command(s, "AUTH", os.environ["VADERIS_PASSWORD"]))   # +OK
    print(command(s, "SET", "hello", "from my laptop"))          # +OK
    print(command(s, "GET", "hello"))                            # $14 ... from my laptop
```

**With the `redis` package** (`pip install redis`; tested with redis-py 8.2):

```python
import os, redis

r = redis.Redis(host="<SERVER_IP>", port=6379, password=os.environ["VADERIS_PASSWORD"],
                protocol=2, decode_responses=True)   # protocol=2: Vaderis speaks RESP2
print(r.ping())
r.set("visits", 0)
print(r.incr("visits"))
```

---

## 8. Persistence, backups and upgrades

Snapshots live in the named Docker volume `vaderis-data`, mounted at `/data`
(file `/data/vaderis.vdb`). They survive container restarts, rebuilds and
`docker compose down`. **`docker compose down -v` deletes the volume and all
data.**

When snapshots are written:

* every `VADERIS_SAVE_INTERVAL` seconds (default 300) if at least
  `VADERIS_SAVE_MIN_CHANGES` write commands happened;
* on graceful shutdown (`VADERIS_SAVE_ON_SHUTDOWN`, default yes);
* on demand: `docker compose exec vaderis vaderis-cli SAVE`.

Writes since the last snapshot are lost if the process is killed abruptly
(power loss, `kill -9`, out-of-memory kill). Each snapshot is written to a
temporary file, flushed to disk, then atomically renamed, so a crash during a
save never damages the previous snapshot.

**Backup:**

```bash
docker compose exec vaderis vaderis-cli SAVE
docker compose cp vaderis:/data/vaderis.vdb ./vaderis-backup-$(date +%F).vdb
```

**Restore:**

```bash
docker compose stop vaderis
docker compose cp ./vaderis-backup-YYYY-MM-DD.vdb vaderis:/data/vaderis.vdb
docker compose start vaderis
docker compose logs vaderis | grep "loaded snapshot"
```

If a snapshot is corrupted or truncated, Vaderis **refuses to start** (exit code 2)
and logs `cannot load snapshot ... checksum mismatch`, rather than starting
empty and later overwriting your data. Restore a backup, or move the file
aside to start empty.

**Upgrade to a new version:**

```bash
cd ~/Vaderis
git pull
docker compose up -d --build          # graceful stop + final snapshot, then start the new image
docker compose ps
```

---

## 9. Configuration reference

Every setting can be given as an environment variable, a config-file line
(`config/vaderis.conf`) or a command-line flag (`--max-clients 100`).
Precedence: defaults < config file < environment < command line.

| Environment variable | Default (binary / Docker image) | Meaning |
|---|---|---|
| `VADERIS_BIND` | `127.0.0.1` / `0.0.0.0` | Interface to listen on. `0.0.0.0` = all IPv4, `::` = all IPv6. In Docker it must be `0.0.0.0`; exposure is controlled by `ports:`. |
| `VADERIS_PORT` | `6379` | TCP port inside the container / on the host for the binary. |
| `VADERIS_PASSWORD` | empty | Password for `AUTH`. Empty disables authentication (then protected mode allows only local clients). |
| `VADERIS_PASSWORD_FILE` | empty | Read the password from a file (Docker/systemd secrets). Mutually exclusive with `VADERIS_PASSWORD`. |
| `VADERIS_PROTECTED_MODE` | `yes` | With no password, refuse non-loopback clients. Disable only on an isolated private network. |
| `VADERIS_MAX_CLIENTS` | `256` | Concurrent connections; extra clients get `-ERR max number of clients reached`. Each client uses one thread. |
| `VADERIS_TIMEOUT` | `0` | Disconnect clients idle for N seconds (0 = never). |
| `VADERIS_DATABASES` | `16` | Number of logical databases (`SELECT 0..N-1`). |
| `VADERIS_PERSISTENCE` | `yes` | Load the snapshot at start-up and allow saving. `no` = pure in-memory. |
| `VADERIS_SNAPSHOT_PATH` | `vaderis.vdb` / `/data/vaderis.vdb` | Snapshot file. Must be on the persistent volume. |
| `VADERIS_SAVE_INTERVAL` | `300` | Seconds between automatic snapshots (0 = disabled). |
| `VADERIS_SAVE_MIN_CHANGES` | `1` | Minimum write commands before an automatic snapshot. |
| `VADERIS_SAVE_ON_SHUTDOWN` | `yes` | Write a snapshot during graceful shutdown. |
| `VADERIS_MAX_BULK_BYTES` | `16mb` | Largest single argument (key or value). Larger requests are rejected before buffering. |
| `VADERIS_MAX_REQUEST_BYTES` | `64mb` | Largest complete command. |
| `VADERIS_EXPIRE_SWEEP_INTERVAL_MS` | `100` | Period of the background expiration sweep. |
| `VADERIS_LOG_LEVEL` | `info` | `debug`, `info`, `warning` or `error`. Logs go to stderr (`docker compose logs`). |

Compose-only variables (in `.env`):

| Variable | Default | Meaning |
|---|---|---|
| `VADERIS_PUBLISH_ADDRESS` | `127.0.0.1` | Host interface the port is published on. `0.0.0.0` exposes it to the network. |
| `VADERIS_HOST_PORT` | `6379` | Host port mapped to the container's 6379. |
| `VADERIS_MEMORY_LIMIT` | `512m` | Container memory limit. All data is in RAM; leave headroom for snapshots. |

Other Compose settings: `restart: unless-stopped` (auto-restart),
`stop_grace_period: 30s` (time for the final snapshot), `read_only: true`,
`cap_drop: [ALL]` and `no-new-privileges` (the server needs no privileges; it
runs as an unprivileged user and writes only to `/data`), and log rotation
(3 × 10 MB).

---

## 10. Running without Docker (systemd)

```bash
sudo apt-get install -y g++ cmake ninja-build python3
git clone https://github.com/md-owais9956/Vaderis.git && cd Vaderis
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
sudo install -m 0755 build/vaderis-server build/vaderis-cli /usr/local/bin/

sudo useradd --system --home-dir /var/lib/vaderis --shell /usr/sbin/nologin vaderis
sudo install -d -m 0750 -o root -g vaderis /etc/vaderis
openssl rand -hex 32 | sudo tee /etc/vaderis/password > /dev/null
sudo chown root:vaderis /etc/vaderis/password && sudo chmod 0640 /etc/vaderis/password

sudo cp deploy/vaderis.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now vaderis
systemctl status vaderis
journalctl -u vaderis -f
```

Here UFW rules do apply (no Docker), so restrict the port with
`sudo ufw allow from <YOUR_IP> to any port 6379 proto tcp`.

---

## 11. Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `Connection refused` from your laptop | Port not published (`VADERIS_PUBLISH_ADDRESS` still `127.0.0.1`), cloud firewall closed, or container not running (`docker compose ps`). |
| Connection hangs / times out | A firewall drops the packets: check the cloud firewall and `DOCKER-USER` rules, and that `<YOUR_IP>` is current. |
| `-DENIED Vaderis is running in protected mode` | No password is set. Set `VADERIS_PASSWORD` in `.env` and run `docker compose up -d`. |
| `NOAUTH Authentication required` | Client did not send `AUTH`; pass the password to your client. |
| `WRONGPASS` | Password mismatch; compare with `.env` (watch for trailing spaces). |
| `-ERR max number of clients reached` | Raise `VADERIS_MAX_CLIENTS` or close idle clients (`VADERIS_TIMEOUT`). |
| Container restarts, log shows `cannot load snapshot` | Corrupted/truncated snapshot (exit code 2). Restore a backup (section 8). |
| `docker compose up` says `Set VADERIS_PASSWORD in .env` | `.env` is missing or the password is empty (step 4). |
| Container `unhealthy` | `docker compose logs vaderis`; then `docker compose exec vaderis vaderis-cli PING`. |

---

## 12. Deployment checklist

- [ ] VPS created with an SSH key; non-root `deploy` user; system updated.
- [ ] Cloud firewall: TCP 22 (and 6379 for Option B) allowed only from your IP.
- [ ] Docker Engine and the Compose plugin installed; `docker run hello-world` works.
- [ ] Repository cloned; `.env` created from `.env.example` with `chmod 600`.
- [ ] `VADERIS_PASSWORD` set to `openssl rand -hex 32` output and stored safely.
- [ ] Exposure decided: Option A (tunnel, default) or Option B (`VADERIS_PUBLISH_ADDRESS=0.0.0.0` plus firewall / `DOCKER-USER` rules).
- [ ] `docker compose up -d --build` succeeded; `docker compose ps` shows `healthy`.
- [ ] `docker compose exec vaderis vaderis-cli PING` returns `PONG`.
- [ ] From your laptop: `python test_client.py --host ... --port 6379` prints `ALL VADERIS TESTS PASSED`.
- [ ] From a different IP (e.g. phone hotspot), the port is **not** reachable (Option B) or refused.
- [ ] Backup procedure tried once (`SAVE` + `docker compose cp`).
- [ ] No sensitive data stored: traffic is not encrypted.
