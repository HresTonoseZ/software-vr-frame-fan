#!/usr/bin/env bash
# One-line install on the Steam Frame (Desktop Mode, Konsole):
#   curl -fsSL https://raw.githubusercontent.com/HresTonoseZ/software-vr-frame-fan/main/packaging/get.sh | bash
# Downloads the package of the newest GitHub release, checks it against its
# .sha256 and runs its installer. The temporary folder is deleted afterwards.
# The same file in FrameAwake, FrameFan, FrameFX and FrameHands except for REPO and NAME.
set -euo pipefail
REPO="HresTonoseZ/software-vr-frame-fan"
NAME="framefan"
ASSET="$NAME-aarch64.tar.gz"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
# The newest release's tag, from where releases/latest redirects: the package and its .sha256
# then come from that one release (".../latest/download/..." can still answer 404 for a
# minute after a release is published). A retry covers that minute too.
url="$(curl -fsSL -o /dev/null -w '%{url_effective}' "https://github.com/$REPO/releases/latest" || true)"
case "$url" in
  */releases/tag/*) base="https://github.com/$REPO/releases/download/${url##*/releases/tag/}" ;;
  *) base="https://github.com/$REPO/releases/latest/download" ;;
esac
echo "Downloading the newest $NAME release ${url##*/releases/tag/}..."
fetch() {
  local i
  for i in 1 2 3 4 5; do
    curl -fsSL "$base/$1" -o "$tmp/$1" && return 0
    [ "$i" = 5 ] || { echo "Download failed; trying again in 10 s..." >&2; sleep 10; }
  done
  return 1
}
fetch "$ASSET"
fetch "$ASSET.sha256"
( cd "$tmp" && sha256sum -c --quiet "$ASSET.sha256" ) || { echo "The download is damaged (checksum mismatch)." >&2; exit 1; }
mkdir "$tmp/pkg"
tar -xzf "$tmp/$ASSET" -C "$tmp/pkg"
bash "$tmp/pkg/$NAME/install.sh"
