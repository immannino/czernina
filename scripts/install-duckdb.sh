#!/bin/sh
# Install the libduckdb that Czernina is tested with into /usr/local, where the linker looks.
#
#   sh install-duckdb.sh          install, or say that it is already there
#   sh install-duckdb.sh --force  replace a different libduckdb, keeping it as *.bak
#
# It verifies the download's checksum, and asks for sudo only if /usr/local is not writable.
set -eu

DUCKDB_VERSION=2.0.1

force=""
case "${1:-}" in
  "") ;;
  --force) force=1 ;;
  *) echo "usage: sh install-duckdb.sh [--force]" >&2; exit 2 ;;
esac

case "$(uname -s)-$(uname -m)" in
  Linux-x86_64) asset=linux-amd64; lib=libduckdb.so; sha=e25502612fed533a243b61f23a2a574daad030e7e88906222a5f0ab30d06769e ;;
  Linux-aarch64) asset=linux-arm64; lib=libduckdb.so; sha=811e8b4d0226f5e531f583aadc798070ffb33b350e3823be563a2ebeb2c68593 ;;
  Darwin-*) asset=osx-universal; lib=libduckdb.dylib; sha=9a4be5a2a31ad5bb8c92bf37f18d59b9c10a79b392d7848cabd6eb2e05837449 ;;
  *) echo "unsupported platform: $(uname -s) $(uname -m)" >&2; exit 1 ;;
esac
target_lib=/usr/local/lib/$lib
target_header=/usr/local/include/duckdb.h

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
curl -fsSL --retry 5 --retry-all-errors -o "$work/duckdb.tar.gz" \
  "https://github.com/duckdb/duckdb/releases/download/v$DUCKDB_VERSION/duckdb-shared-libs-$asset.tar.gz"
# shasum is what macOS has; sha256sum is what minimal Linux images have.
if command -v sha256sum >/dev/null; then
  (cd "$work" && echo "$sha  duckdb.tar.gz" | sha256sum -c - >/dev/null)
else
  (cd "$work" && echo "$sha  duckdb.tar.gz" | shasum -a 256 -c - >/dev/null)
fi
mkdir "$work/duckdb"
tar -xzf "$work/duckdb.tar.gz" -C "$work/duckdb"
new_lib=$(find "$work/duckdb" -name "$lib")
new_header=$(find "$work/duckdb" -name duckdb.h)

# macOS releases come both universal and arm64-only, so accept any arm64 build of the version.
installed() {
  cmp -s "$new_header" "$target_header" || return 1
  cmp -s "$new_lib" "$target_lib" && return 0
  [ "$(uname -s)" = Darwin ] && [ -e "$target_lib" ] &&
    lipo -archs "$target_lib" 2>/dev/null | grep -qw arm64 &&
    LC_ALL=C grep -qaF "v$DUCKDB_VERSION" "$target_lib"
}

if installed; then
  echo "DuckDB $DUCKDB_VERSION is already installed in /usr/local."
  exit 0
fi

# Never replace somebody's own DuckDB without being told to.
different=""
for pair in "$new_lib:$target_lib" "$new_header:$target_header"; do
  new=${pair%%:*} old=${pair#*:}
  if [ -e "$old" ] && ! cmp -s "$new" "$old"; then different="$different $old"; fi
done
if [ -n "$different" ] && [ -z "$force" ]; then
  echo "These files exist and are not DuckDB $DUCKDB_VERSION:$different" >&2
  echo "Nothing was changed. Run again with --force to replace them; the old files are kept as *.bak." >&2
  exit 1
fi

sudo=""
for dir in /usr/local/lib /usr/local/include; do
  probe=$dir
  [ -d "$probe" ] || probe=/usr/local
  [ -w "$probe" ] || sudo=sudo
done
[ "$(id -u)" -ne 0 ] || sudo=""
[ -z "$sudo" ] || echo "Writing to /usr/local needs sudo."

$sudo mkdir -p /usr/local/lib /usr/local/include
for old in $different; do $sudo cp -p "$old" "$old.bak"; done
$sudo install -m 755 "$new_lib" "$target_lib"
$sudo install -m 644 "$new_header" "$target_header"
if [ "$(uname -s)" = Linux ] && command -v ldconfig >/dev/null; then $sudo ldconfig; fi
echo "Installed DuckDB $DUCKDB_VERSION in /usr/local."
