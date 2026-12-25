#!/bin/sh
# Fail if the versions written in docs and the lock file drift from the pins.
set -eu
cd "$(dirname "$0")/../.."

blood=$(sed -n 's/^ *toolchain: "\(.*\)"$/\1/p' workspace.blood)
duckdb=$(sed -n 's/^DUCKDB_VERSION=//p' .github/scripts/setup-linux.sh)
status=0

fail() { echo "version drift: $*" >&2; status=1; }

grep -q "refs/tags/v$blood\"" package.lock || fail "package.lock is not at Blood $blood (run blood pkg update)"
for file in README.md site/template.html; do
  grep -q "Blood $blood" "$file" || fail "$file does not say Blood $blood"
  grep -q "DuckDB $duckdb" "$file" || fail "$file does not say DuckDB $duckdb"
done
grep -q "releases/tag/v$duckdb)" README.md || fail "README.md download link is not DuckDB $duckdb"

# Install commands must all name the same Czernina tag.
tags=$(grep -ohE 'czernina@v[0-9.]+|tag: "v[0-9.]+"' README.md site/build.py | grep -oE 'v[0-9.]+' | sort -u)
[ "$(echo "$tags" | wc -l)" -eq 1 ] || fail "README.md and site/build.py name different Czernina tags: $(echo $tags)"

[ "$status" -ne 0 ] || echo "versions agree: Blood $blood, DuckDB $duckdb, Czernina $tags"
exit "$status"
