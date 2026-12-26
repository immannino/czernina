#!/bin/sh
# Install the pinned libduckdb (into /usr/local) and Blood toolchain (into ~/.blood) on Linux or
# macOS. It overwrites any libduckdb already in /usr/local, so it is meant for CI and containers.
set -eu

DUCKDB_VERSION=2.0.1
# The Blood pin lives in workspace.blood. Set BLOOD_VERSION to try another release.
root=$(cd "$(dirname "$0")/../.." && pwd)
BLOOD_VERSION=${BLOOD_VERSION:-$(sed -n 's/^ *toolchain: "\(.*\)"$/\1/p' "$root/workspace.blood")}
[ -n "$BLOOD_VERSION" ] || { echo "no toolchain pin in workspace.blood" >&2; exit 1; }

case "$(uname -s)-$(uname -m)" in
  Linux-x86_64) asset=linux-amd64; lib=libduckdb.so; sha=e25502612fed533a243b61f23a2a574daad030e7e88906222a5f0ab30d06769e ;;
  Linux-aarch64) asset=linux-arm64; lib=libduckdb.so; sha=811e8b4d0226f5e531f583aadc798070ffb33b350e3823be563a2ebeb2c68593 ;;
  Darwin-*) asset=osx-universal; lib=libduckdb.dylib; sha=9a4be5a2a31ad5bb8c92bf37f18d59b9c10a79b392d7848cabd6eb2e05837449 ;;
  *) echo "unsupported platform: $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac

sudo=""
[ "$(id -u)" -eq 0 ] || sudo=sudo

work=$(mktemp -d)
cd "$work"
curl -fsSL --retry 5 --retry-all-errors -o duckdb.tar.gz "https://github.com/duckdb/duckdb/releases/download/v$DUCKDB_VERSION/duckdb-shared-libs-$asset.tar.gz"
# shasum is what macOS has; sha256sum is what minimal Linux images have.
if command -v sha256sum >/dev/null; then
  echo "$sha  duckdb.tar.gz" | sha256sum -c -
else
  echo "$sha  duckdb.tar.gz" | shasum -a 256 -c -
fi
mkdir duckdb
tar -xzf duckdb.tar.gz -C duckdb
$sudo mkdir -p /usr/local/lib /usr/local/include
$sudo install -m 755 "$(find duckdb -name "$lib")" "/usr/local/lib/$lib"
$sudo install -m 644 "$(find duckdb -name duckdb.h)" /usr/local/include/duckdb.h
[ "$(uname -s)" != Linux ] || $sudo ldconfig

curl -fsSL --retry 5 --retry-all-errors -o install.sh "https://raw.githubusercontent.com/anomalyco/blood/v$BLOOD_VERSION/tools/install/install.sh"
sh install.sh --version "$BLOOD_VERSION"
