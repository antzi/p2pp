# syntax=docker/dockerfile:1
# Peeria Node — headless peer-to-peer server (p2ppd)

FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
        git \
        ca-certificates \
        pkg-config \
        libssl-dev \
        libminiupnpc-dev \
        libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S . -B build \
        -DCMAKE_BUILD_TYPE=Release \
        -DP2PP_NO_DESKTOP=ON \
        -DP2PP_QML_UI=OFF \
        -DP2PP_SERVER=ON \
    && cmake --build build --target p2ppd -j"$(nproc)"

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive \
    PEERIA_DATA_DIR=/data \
    PEERIA_HTTP_BIND=0.0.0.0 \
    PEERIA_HTTP_PORT=8787 \
    PEERIA_LISTEN_PORT=6881 \
    PEERIA_DHT_PORT=6881

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        tini \
        libminiupnpc17 \
        libssl3t64 \
        openssh-server \
        openssh-client \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --home-dir /data --shell /usr/sbin/nologin peeria \
    && mkdir -p /data /shared /run/sshd \
    && chown -R peeria:peeria /data /shared /run/sshd

COPY --from=builder /src/build/server/p2ppd /usr/local/bin/p2ppd

USER peeria
VOLUME ["/data"]
EXPOSE 8787/tcp 6881/tcp 6881/udp 2222/tcp 16881/tcp

HEALTHCHECK --interval=30s --timeout=5s --start-period=20s --retries=3 \
    CMD curl -fsS "http://127.0.0.1:${PEERIA_HTTP_PORT}/api/health" || exit 1

ENTRYPOINT ["/usr/bin/tini", "--", "/usr/local/bin/p2ppd"]
