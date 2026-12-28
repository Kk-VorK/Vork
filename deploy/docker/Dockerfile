# syntax=docker/dockerfile:1
# Multi-stage build for klibd, k-cli, klib-http and klib-redis.
# The runtime image is portable across linux/amd64 and linux/arm64 by keeping
# native CPU tuning disabled.

FROM debian:trixie-slim AS build

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential \
      cmake \
      ninja-build \
      libeigen3-dev \
      python3 \
      python3-dev \
      pybind11-dev \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src

COPY CMakeLists.txt ./
COPY include ./include
COPY src ./src
COPY py ./py
COPY tests ./tests
COPY sdk ./sdk

RUN cmake -S . -B build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DKLIB_ENABLE_NATIVE_OPT=OFF \
 && cmake --build build \
      --target klibd k-cli klib-http klib-redis \
      -j"$(nproc)"

FROM debian:trixie-slim AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libstdc++6 \
      curl \
      passwd \
 && rm -rf /var/lib/apt/lists/* \
 && groupadd --system --gid 10001 klib \
 && useradd --system --uid 10001 --gid klib \
      --home-dir /var/lib/klibd --shell /usr/sbin/nologin klib \
 && mkdir -p /var/lib/klibd /run/klibd /etc/klibd \
 && chown -R 10001:10001 /var/lib/klibd /run/klibd /etc/klibd \
 && chmod 0750 /var/lib/klibd /run/klibd /etc/klibd

COPY --from=build /src/build/klibd /src/build/k-cli /src/build/klib-http /src/build/klib-redis /usr/local/bin/
COPY deploy/docker/klib-entrypoint.sh /usr/local/bin/klib-entrypoint
COPY deploy/docker/klib-healthcheck.sh /usr/local/bin/klib-healthcheck

RUN chmod 0755 /usr/local/bin/klib-entrypoint /usr/local/bin/klib-healthcheck

LABEL org.opencontainers.image.title="klib" \
      org.opencontainers.image.version="2.8.0" \
      org.opencontainers.image.description="klibd, klib-http, klib-redis and k-cli"

WORKDIR /var/lib/klibd
USER 10001:10001

VOLUME ["/var/lib/klibd", "/run/klibd"]
EXPOSE 8085 6379
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=30s --timeout=5s --start-period=5s --retries=3 \
  CMD ["/usr/local/bin/klib-healthcheck"]

ENTRYPOINT ["/usr/local/bin/klib-entrypoint"]
CMD ["klibd"]
