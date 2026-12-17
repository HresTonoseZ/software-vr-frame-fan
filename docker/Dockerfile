# Reproducible aarch64 build. On an x86 PC Docker runs it under QEMU
# (Docker Desktop has it built in), which is slow but needs no toolchain setup.
#   docker buildx build --platform linux/arm64 -f docker/Dockerfile --target export -o dist .
#
# Debian bookworm (glibc 2.36) keeps the binaries compatible with any newer
# glibc on SteamOS.
FROM --platform=linux/arm64 debian:bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build git ca-certificates xz-utils python3 \
      libegl-dev libgles-dev libx11-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN BUILD_DIR=/build OUT_DIR=/out bash packaging/package.sh

FROM scratch AS export
COPY --from=build /out/ /
