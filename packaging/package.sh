#!/usr/bin/env bash
# Configure, build, test and package the app: dist/<app>-<arch>.tar.gz and its .sha256.
#   native aarch64:  bash packaging/package.sh
#   cross from x86:  TOOLCHAIN=cmake/aarch64-linux-gnu.cmake bash packaging/package.sh
# BUILD_DIR and OUT_DIR move the build and the output (Docker, deploy.ps1 -FromSource).
# The same file in FrameAwake, FrameFan, FrameFX and FrameHands except for APP.
set -euo pipefail
APP=framefan

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build}"
OUT="${OUT_DIR:-$ROOT/dist}"
ARCH="aarch64"
[ -z "${TOOLCHAIN:-}" ] && ARCH="$(uname -m)"

args=(-S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release)
[ -n "${TOOLCHAIN:-}" ] && args+=("-DCMAKE_TOOLCHAIN_FILE=$ROOT/$TOOLCHAIN")
cmake "${args[@]}"
cmake --build "$BUILD"
ctest --test-dir "$BUILD" --output-on-failure

rm -rf "$BUILD/pkg"
cmake --install "$BUILD" --prefix "$BUILD/pkg/$APP"
mkdir -p "$OUT"
archive="$APP-$ARCH.tar.gz"
tar -czf "$OUT/$archive" -C "$BUILD/pkg" "$APP"
( cd "$OUT" && sha256sum "$archive" > "$archive.sha256" )
echo "package: $OUT/$archive (+ .sha256)"
