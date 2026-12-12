# syntax=docker/dockerfile:1

# ---------------------------------------------------------------------------
# Stage 1: build and unit-test
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS build

RUN apt-get update \
 && apt-get install -y --no-install-recommends g++ cmake ninja-build \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY include ./include
COPY src ./src
COPY tests ./tests
COPY benchmarks ./benchmarks

# Release build; the unit tests must pass for the image to build.
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DVADERIS_WARNINGS_AS_ERRORS=ON \
 && cmake --build build \
 && ./build/vaderis-unit-tests \
 && strip build/vaderis-server build/vaderis-cli build/vaderis-benchmark

# ---------------------------------------------------------------------------
# Stage 2: minimal runtime image (no compiler, runs as an unprivileged user)
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS runtime

RUN groupadd --system --gid 10001 vaderis \
 && useradd --system --uid 10001 --gid vaderis --home-dir /data --no-create-home \
            --shell /usr/sbin/nologin vaderis \
 && mkdir -p /data \
 && chown vaderis:vaderis /data

COPY --from=build /src/build/vaderis-server /src/build/vaderis-cli /src/build/vaderis-benchmark /usr/local/bin/

# Container defaults. Listening on 0.0.0.0 *inside* the container is required
# for Docker port publishing; what is reachable from outside is decided by the
# `ports:` mapping and your firewall. Remote clients additionally need a
# password: protected mode refuses them otherwise.
ENV VADERIS_BIND=0.0.0.0 \
    VADERIS_PORT=6379 \
    VADERIS_SNAPSHOT_PATH=/data/vaderis.vdb \
    VADERIS_SAVE_INTERVAL=300 \
    VADERIS_LOG_LEVEL=info

USER vaderis
WORKDIR /data
VOLUME ["/data"]
EXPOSE 6379

# vaderis-cli reads VADERIS_PORT and VADERIS_PASSWORD(_FILE) from the container
# environment and exits 0 only if PING returns PONG.
HEALTHCHECK --interval=15s --timeout=5s --start-period=10s --retries=3 \
    CMD ["vaderis-cli", "--health"]

# vaderis-server handles SIGTERM: it stops accepting, disconnects clients,
# writes a final snapshot and exits 0. Give it time with stop_grace_period.
STOPSIGNAL SIGTERM
ENTRYPOINT ["vaderis-server"]
