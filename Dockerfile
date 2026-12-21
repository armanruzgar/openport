# OpenPort in one container: the C++ engine and the web terminal it serves.
#
#   docker build -t openport .
#   docker run --rm -p 8080:8080 openport                              # demo market under Replay, no key
#   docker run --rm -p 8080:8080 -e DATABENTO_API_KEY openport --provider databento --symbols SPX,SPY

# Base images are named by digest, so a rebuild of one commit starts from the same
# files; Dependabot proposes newer ones (.github/dependabot.yml).
FROM node:26-slim@sha256:a74d637856659a6f5bb7e8e815a0c9c0be1901711ae0d0279c1e8a53e8d0c27e AS web
WORKDIR /web
COPY web/package.json web/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY web/ ./
# The type check includes web tests, which share the C++ template parity fixture.
COPY tests/data/template-parity.json /tests/data/template-parity.json
RUN npm run build

FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd AS build
ARG DEBIAN_FRONTEND=noninteractive
ARG OPENPORT_BUILD_REVISION=unknown
# Ubuntu's mirrors can list a package for a while after it stops serving it (a 404),
# so each apt step retries from a fresh index.
RUN for attempt in 1 2 3; do \
      apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build ca-certificates \
        libboost-dev libssl-dev zlib1g-dev libzstd-dev && break; \
      [ "$attempt" -lt 3 ] || exit 1; sleep 30; \
    done \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake cmake
COPY include include
COPY src src
COPY apps apps
# Configure embeds the stress shocks and the built-in scenarios and objectives. The
# tests and benchmarks are not built here, so their sources stay out: an edit to them
# keeps the cached engine build.
COPY data data
COPY scenarios scenarios
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DOPENPORT_BUILD_REVISION="$OPENPORT_BUILD_REVISION" \
      -DOPENPORT_BUILD_TESTS=OFF -DOPENPORT_BUILD_BENCHMARKS=OFF \
    && cmake --build build --target openportd openport-probe -j3

FROM ubuntu:26.04@sha256:a8417def3fc37c2d8cf513fe69ef871d415a45a27847779fae461c5047710edd
ARG DEBIAN_FRONTEND=noninteractive
RUN for attempt in 1 2 3; do \
      apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates libssl3t64 zlib1g libzstd1 && break; \
      [ "$attempt" -lt 3 ] || exit 1; sleep 30; \
    done \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --home /var/lib/openport openport \
    && mkdir -p /var/lib/openport \
    && chown openport:openport /var/lib/openport
COPY --from=build /src/build/apps/openportd /src/build/apps/openport-probe /usr/local/bin/
COPY --from=web /web/dist /usr/share/openport/web
# The web terminal carries its own notices; these cover openportd and openport-probe.
COPY LICENSE THIRD_PARTY_NOTICES.txt /usr/share/doc/openport/
COPY tools/docker-entrypoint.sh /usr/local/bin/openport-entrypoint
VOLUME ["/var/lib/openport"]
ENV HOME=/var/lib/openport
USER openport
EXPOSE 8080
# Listening on every interface, the server takes orders only with a write token: it
# keeps one in the volume and prints a link that saves it in a browser tab. The
# entrypoint adds those settings to a server start, but not to --backtest,
# --import-day or --verify-run, which refuse them.
ENTRYPOINT ["/bin/sh", "/usr/local/bin/openport-entrypoint"]
CMD ["--provider", "cboe", "--symbols", "SPX,SPY,QQQ,IWM,DIA"]
