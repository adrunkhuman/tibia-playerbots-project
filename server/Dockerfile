# syntax=docker/dockerfile:1

FROM ubuntu:24.04 AS toolchain

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get install --no-install-recommends -y \
        build-essential \
        ccache \
        cmake \
        lld \
        luajit \
        ninja-build \
        libboost-date-time-dev \
        libboost-iostreams-dev \
        libboost-system-dev \
        libcrypto++-dev \
        libfmt-dev \
        libluajit-5.1-dev \
        libmysqlclient-dev \
        libpugixml-dev \
    && rm -rf /var/lib/apt/lists/*

FROM toolchain AS builder

ENV CCACHE_SLOPPINESS=pch_defines,time_macros

# Dev and CI default to fast non-LTO links on all available cores; pass
# --build-arg ENABLE_LTO=ON for release/benchmark binaries.
ARG ENABLE_LTO=OFF
ARG BUILD_JOBS=0

WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake ./cmake
COPY src ./src

RUN --mount=type=cache,target=/root/.cache/ccache \
    JOBS="${BUILD_JOBS}"; \
    if [ "${JOBS}" = "0" ] || [ -z "${JOBS}" ]; then JOBS="$(nproc)"; fi; \
    cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache \
        -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
        -DCMAKE_CXX_FLAGS=-fpch-preprocess \
        -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld \
        -DENABLE_LTO="${ENABLE_LTO}" \
        -DDISABLE_STATS=1 \
        -DSKIP_GIT=ON \
        -DUSE_LUAJIT=ON \
    && cmake --build build --parallel "${JOBS}" \
    && ccache --show-stats

FROM ubuntu:24.04 AS runtime-base

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
    && apt-get install --no-install-recommends -y \
        libboost-date-time-dev \
        libboost-iostreams-dev \
        libboost-system-dev \
        libcrypto++-dev \
        libfmt-dev \
        libluajit-5.1-dev \
        libmysqlclient-dev \
        libpugixml-dev \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --create-home --uid 10001 angelion \
    && mkdir -p /var/cache/angelion \
    && chown angelion:angelion /var/cache/angelion

WORKDIR /app
# Copy the large mostly-static datapack before the server binary so C++-only
# rebuilds reuse the cached data layer locally and in CI.
COPY --chown=angelion:angelion data ./data
COPY --chown=angelion:angelion config.lua key.pem ./

EXPOSE 7171 7172

USER angelion

CMD ["./tfs"]

# CI target: packages a binary compiled in the toolchain image with a persisted ccache.
FROM runtime-base AS runtime-prebuilt
COPY --from=prebuilt /tfs ./tfs

# Default target: self-contained build for local docker compose / docker build.
FROM runtime-base AS runtime
COPY --from=builder /src/build/tfs ./tfs
