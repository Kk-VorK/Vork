# syntax=docker/dockerfile:1
# Multi-stage build for vorkd, vork-cli, vork-http and vork-redis.
# The runtime image is portable across linux/amd64 and linux/arm64 by keeping
# native CPU tuning disabled.

FROM debian:trixie-slim AS build

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      build-essential \
      cmake \
      ninja-build \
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
      -DVORK_ENABLE_NATIVE_OPT=OFF \
      -DVORK_ENABLE_MATH=OFF \
 && cmake --build build \
      --target vorkd vork-cli vork-http vork-redis \
      -j"$(nproc)"

FROM debian:trixie-slim AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      libstdc++6 \
      curl \
      passwd \
 && rm -rf /var/lib/apt/lists/* \
 && groupadd --system --gid 10001 vork \
 && useradd --system --uid 10001 --gid vork \
      --home-dir /var/lib/vorkd --shell /usr/sbin/nologin vork \
 && mkdir -p /var/lib/vorkd /run/vorkd /etc/vorkd \
 && chown -R 10001:10001 /var/lib/vorkd /run/vorkd /etc/vorkd \
 && chmod 0750 /var/lib/vorkd /run/vorkd /etc/vorkd

COPY --from=build /src/build/vorkd /src/build/vork-cli /src/build/vork-http /src/build/vork-redis /usr/local/bin/
COPY deploy/docker/vork-entrypoint.sh /usr/local/bin/vork-entrypoint
COPY deploy/docker/vork-healthcheck.sh /usr/local/bin/vork-healthcheck

# BusyBox aliases and the legacy k-cli name point at vork-cli.
RUN chmod 0755 /usr/local/bin/vork-entrypoint /usr/local/bin/vork-healthcheck \
 && for alias in k-get k-put k-del k-scan k-keys k-tables k-stats k-ping k-save k-config k-inspect k-overlay k-last k-cli; do \
      ln -sf vork-cli "/usr/local/bin/$alias"; \
    done

LABEL org.opencontainers.image.title="vork" \
      org.opencontainers.image.version="2.10.0" \
      org.opencontainers.image.description="vorkd, vork-http, vork-redis and vork-cli"

WORKDIR /var/lib/vorkd
USER 10001:10001

VOLUME ["/var/lib/vorkd", "/run/vorkd"]
EXPOSE 8085 6379
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=30s --timeout=5s --start-period=5s --retries=3 \
  CMD ["/usr/local/bin/vork-healthcheck"]

ENTRYPOINT ["/usr/local/bin/vork-entrypoint"]
CMD ["vorkd"]
