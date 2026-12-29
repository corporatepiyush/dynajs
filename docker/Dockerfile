# One multi-stage Dockerfile for every container gate. Replaces eleven
# near-identical files, five of which nothing referenced any more.
#
#   docker build --target <t> -f docker/Dockerfile .
#
#   deps         CACHED glibc toolchain for docker/linux.sh and
#                docker/build-and-test.sh. Built once, reused forever.
#   deps-musl    CACHED musl toolchain for docker/build-and-test.sh.
#   uring-tests  io_uring + port-binding tests, BOTH backends
#   uring-bench  io_uring throughput
#   bench        Linux benchmark run against Node
#   profile      perf/wrk profiling run
#   dev          interactive toolchain, no build
#
# The test battery itself (glibc, musl, emulated amd64) runs as EPHEMERAL
# containers against the cached deps images -- see docker/build-and-test.sh.
# Nothing here builds a test image per run, and a run pays no package installs.
#
# Why one file: the eleven differed only in base image, package list and final
# command, and the drift showed -- three pinned different Debian/Alpine tags for
# the same job. A stage that shares its base with another cannot drift from it.

# ---------------------------------------------------------------- bases -----
# A CACHED deps image for docker/linux.sh. Every ad-hoc `docker run` that
# apt-installs its own toolchain pays ~8 packages per run; this pays once.
# Superset of base-deb: adds liburing (io_uring backend) and coreutils (stdbuf,
# which is how a crash's last line survives a fully-buffered stdout).
# libzstd-dev/libbrotli-dev are CONFIGURATION PARITY: without them CONFIG_ZSTD
# and brotli auto-disable and a run silently tests a SMALLER engine than ships.
# Base image is Ubuntu 26.04 LTS (Resolute Raccoon): ships OpenSSL 3.5 LTS
# (matching build.sh DEP_OPENSSL_SERIES=3.5), liburing 2.14, glibc 2.43,
# PostgreSQL 18, and Redis 8. Homebrew on Linux supplies the latest Clang/LLD
# and GCC 16 cleanly on both amd64 and arm64.
FROM ubuntu:26.04 AS deps
ENV DEBIAN_FRONTEND=noninteractive
# The COMPLETE Linux toolchain for this project, built once and reused by
# docker/linux.sh. Deliberately a superset of what any single build needs:
#   BOTH compilers -- the build engine defaults to gcc and takes clang via
#     CONFIG_CLANG=y; a missing gcc fails with "gcc: No such file or directory",
#     which reads as a broken build rather than a missing package.
#   libclang-rt-dev -- clang's SANITIZER RUNTIMES. Without it an ASan build
#     fails at LINK, not at compile, so it looks like a code error.
#   gdb/valgrind -- a crash with no symbols is otherwise undiagnosable here.
#   liburing-dev  -- the io_uring backend exists only on Linux.
#   zip/unzip     -- TEST dependencies: tests/compress/test_compress_fn_spec.js SKIPS zip interop without them,
#                    and a skip reads as a pass in the summary line.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      clang lld llvm libclang-rt-dev \
      gcc g++ make libc6-dev pkg-config \
      gdb valgrind binutils file \
      libssl-dev liburing-dev zlib1g-dev \
      libzstd-dev libbrotli-dev \
      python3 bash dash gawk coreutils git ca-certificates curl procps \
      zip unzip lz4 xz-utils time openssh-client \
      redis-server postgresql \
 && rm -rf /var/lib/apt/lists/*
# SQLite is a hard dependency at the pinned release (build.sh DEP_SQLITE_MIN); Ubuntu 26.04 ships 3.46,
# so the image builds it, static, into /usr/local (pkg-config searches there first). No
# libsqlite3-dev beside it: two sqlite3.h on the include path is how a build silently mixes versions.
COPY docker/build-sqlite.sh /tmp/build-sqlite.sh
RUN WORK=/tmp/sqlite sh /tmp/build-sqlite.sh /usr/local && rm -rf /tmp/sqlite /tmp/build-sqlite.sh
WORKDIR /work
# PyYAML at the EXACT version tests/yaml/test_yaml_fn_spec.js names as its oracle.
# Without it that differential skips itself (and FAILS where the leg sets
# DYNAJS_REQUIRE_TOOLS=1), so dyna:yaml's folding is unchecked on Linux. Kept
# as its own layer so adding it does not rebuild the toolchain layer above.
RUN apt-get update \
 && apt-get install -y --no-install-recommends python3-pip \
 && pip3 install --break-system-packages --no-cache-dir PyYAML==6.0.3 \
 && rm -rf /var/lib/apt/lists/*

# Homebrew on Linux (/home/linuxbrew/.linuxbrew, the default prefix so prebuilt
# amd64/arm64 bottles pour without compiling from source) supplies the latest
# LLVM/Clang, LLD, and GCC ahead of distro compilers.
# Run `su - linuxbrew -c "brew ..."` (Homebrew refuses root) to add extra packages.
RUN useradd -m -s /bin/bash linuxbrew \
 && mkdir -p /home/linuxbrew/.linuxbrew/Homebrew /home/linuxbrew/.linuxbrew/bin \
 && chown -R linuxbrew:linuxbrew /home/linuxbrew \
 && su - linuxbrew -c 'set -e; \
      git clone --depth=1 https://github.com/Homebrew/brew /home/linuxbrew/.linuxbrew/Homebrew; \
      ln -s ../Homebrew/bin/brew /home/linuxbrew/.linuxbrew/bin/brew; \
      HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_ANALYTICS=1 /home/linuxbrew/.linuxbrew/bin/brew install llvm lld gcc; \
      HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_ANALYTICS=1 /home/linuxbrew/.linuxbrew/bin/brew cleanup --prune=all; \
      rm -rf /home/linuxbrew/.cache' \
 && GCC_REAL="$(ls /home/linuxbrew/.linuxbrew/bin/gcc-[0-9]* | sort -t- -k2 -n | tail -1)" \
 && GXX_REAL="$(ls /home/linuxbrew/.linuxbrew/bin/g++-[0-9]* | sort -t- -k2 -n | tail -1)" \
 && ln -sfn "$GCC_REAL" /usr/local/bin/gcc \
 && ln -sfn "$GXX_REAL" /usr/local/bin/g++
ENV HOMEBREW_PREFIX="/home/linuxbrew/.linuxbrew" \
    HOMEBREW_CELLAR="/home/linuxbrew/.linuxbrew/Cellar" \
    HOMEBREW_REPOSITORY="/home/linuxbrew/.linuxbrew/Homebrew" \
    PATH="/home/linuxbrew/.linuxbrew/opt/llvm/bin:/home/linuxbrew/.linuxbrew/opt/lld/bin:/usr/local/sbin:/usr/local/bin:/home/linuxbrew/.linuxbrew/bin:/home/linuxbrew/.linuxbrew/sbin:/usr/sbin:/usr/bin:/sbin:/bin"
RUN clang --version | head -1 && gcc --version | head -1 && su - linuxbrew -c '/home/linuxbrew/.linuxbrew/bin/brew --version | head -1'

# The db tests need redis + postgres RUNNING, not just installed; the binaries
# in this image are started by the test-runner invocation, not by the image:
#   redis-server --port 56379 --daemonize yes --save ''
#   pg_ctlcluster <ver> main start   # then: ALTER ROLE ... / trust in pg_hba
# (tests/redis/test_redis_fn_spec.js spawns redis itself; postgres must be up.)

# The same contract for musl: a CACHED toolchain the test runs never rebuild.
# Same package list as base-musl had -- clang, lld, the parity dev headers
# (openssl/zstd/brotli -- CONFIGURATION PARITY, not extras: without them the
# build refuses (OpenSSL, SQLite are hard dependencies) or CONFIG_ZSTD/brotli
# auto-disable and a run silently tests a SMALLER engine than ships).
# Alpine 3.22: the first release on the OpenSSL 3.5 LTS line (3.21 has 3.3, which build.sh refuses).
FROM alpine:3.22 AS deps-musl
RUN apk add --no-cache gcc clang llvm lld make musl-dev linux-headers compiler-rt bash zip unzip lz4 python3 time openssh-keygen \
      openssl openssl-dev zstd-dev brotli-dev git curl pkgconf perl-utils coreutils
COPY docker/build-sqlite.sh /tmp/build-sqlite.sh
RUN CC=clang WORK=/tmp/sqlite sh /tmp/build-sqlite.sh /usr/local && rm -rf /tmp/sqlite /tmp/build-sqlite.sh
WORKDIR /work
RUN apk add --no-cache py3-pip \
 && pip3 install --break-system-packages --no-cache-dir PyYAML==6.0.3

FROM ubuntu:26.04 AS base-deb
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      clang lld make libc6-dev pkgconf ca-certificates curl python3 bash dash gawk zip unzip lz4 \
      libssl-dev libzstd-dev libbrotli-dev git \
 && rm -rf /var/lib/apt/lists/*
COPY docker/build-sqlite.sh /tmp/build-sqlite.sh
RUN CC=clang WORK=/tmp/sqlite sh /tmp/build-sqlite.sh /usr/local && rm -rf /tmp/sqlite /tmp/build-sqlite.sh
WORKDIR /src

# ------------------------------------------------------------- io_uring -----
# liburing only exists here. Both backends are exercised, and the tests need
# --security-opt seccomp=unconfined because io_uring setup is filtered by the
# default profile.
FROM base-deb AS base-uring
RUN apt-get update \
 && apt-get install -y --no-install-recommends liburing-dev apache2-utils \
 && rm -rf /var/lib/apt/lists/*
COPY . .
# uring-tests/uring-bench run BOTH backends through /usr/local/bin/dyna-epoll
# and /usr/local/bin/dyna-uring, so both binaries are built here and installed
# where the scripts look (audit 13.5.1). IO_URING=1 changes the flags, so the
# second build rebuilds every object; the epoll build is the default backend.
# WERROR=0: the x86 SIMD sources trip -Wdouble-promotion under amd64/qemu.
RUN ./build.sh clean >/dev/null \
 && CC=clang WERROR=0 ./build.sh release \
 && install -m755 dynajs /usr/local/bin/dyna-epoll \
 && CC=clang WERROR=0 IO_URING=1 ./build.sh release \
 && install -m755 dynajs /usr/local/bin/dyna-uring

FROM base-uring AS uring-tests
COPY docker/uring-tests.sh /usr/local/bin/uring-tests.sh
CMD ["/usr/local/bin/uring-tests.sh"]

FROM base-uring AS uring-bench
COPY docker/uring-bench.sh /usr/local/bin/uring-bench.sh
CMD ["/usr/local/bin/uring-bench.sh"]

FROM base-uring AS uring-app
COPY docker/uring-app-test.sh /usr/local/bin/uring-app-test.sh
CMD ["/usr/local/bin/uring-app-test.sh"]

# ------------------------------------------------------------ benchmarks ----
# Node 26 is the comparison baseline, layered onto base-deb (Ubuntu 26.04 with
# OpenSSL 3.5 + SQLite >= 3.55) so DynaJS builds cleanly beside it.
FROM node:26-trixie-slim AS node-bin

FROM base-deb AS base-bench
ENV DEBIAN_FRONTEND=noninteractive
COPY --from=node-bin /usr/local/bin/node /usr/local/bin/node
RUN apt-get update \
 && apt-get install -y --no-install-recommends libstdc++6 \
 && rm -rf /var/lib/apt/lists/* \
 && node --version
WORKDIR /src
COPY . .
RUN CC=clang WERROR=0 ./build.sh release

FROM base-bench AS bench
CMD ["bash", "/src/bench/bench_linux.sh"]

FROM base-bench AS profile
RUN apt-get update \
 && apt-get install -y --no-install-recommends wrk linux-perf \
 && rm -rf /var/lib/apt/lists/*
CMD ["bash", "/src/docker/profile-run.sh"]

# --------------------------------------------------------------- dev shell --
FROM deps AS dev
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      wrk apache2-utils strace lsof iproute2 netcat-openbsd \
      openssh-server mosquitto mosquitto-clients jq ripgrep \
      procps psmisc \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /work
CMD ["bash"]
