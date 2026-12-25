#!/bin/sh
# Install the pinned libduckdb (into /usr/local) and Blood toolchain (into ~/.blood) on Linux.
set -eu

DUCKDB_VERSION=2.0.1
# The Blood pin lives in workspace.blood. Set BLOOD_VERSION to try another release.
root=$(cd "$(dirname "$0")/../.." && pwd)
BLOOD_VERSION=${BLOOD_VERSION:-$(sed -n 's/^ *toolchain: "\(.*\)"$/\1/p' "$root/workspace.blood")}
[ -n "$BLOOD_VERSION" ] || { echo "no toolchain pin in workspace.blood" >&2; exit 1; }

case "$(uname -m)" in
  x86_64) arch=amd64; sha=e25502612fed533a243b61f23a2a574daad030e7e88906222a5f0ab30d06769e ;;
  aarch64) arch=arm64; sha=811e8b4d0226f5e531f583aadc798070ffb33b350e3823be563a2ebeb2c68593 ;;
  *) echo "unsupported architecture: $(uname -m)" >&2; exit 1 ;;
esac

sudo=""
[ "$(id -u)" -eq 0 ] || sudo=sudo

work=$(mktemp -d)
cd "$work"
curl -fsSL --retry 5 --retry-all-errors -o duckdb.tar.gz "https://github.com/duckdb/duckdb/releases/download/v$DUCKDB_VERSION/duckdb-shared-libs-linux-$arch.tar.gz"
echo "$sha  duckdb.tar.gz" | sha256sum -c -
mkdir duckdb
tar -xzf duckdb.tar.gz -C duckdb
$sudo install -m 755 "$(find duckdb -name libduckdb.so)" /usr/local/lib/libduckdb.so
$sudo install -m 644 "$(find duckdb -name duckdb.h)" /usr/local/include/duckdb.h
$sudo ldconfig

curl -fsSL --retry 5 --retry-all-errors -o install.sh "https://raw.githubusercontent.com/anomalyco/blood/v$BLOOD_VERSION/tools/install/install.sh"
sh install.sh --version "$BLOOD_VERSION"
