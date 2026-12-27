#!/bin/sh
# Install the pinned libduckdb (into /usr/local) and Blood toolchain (into ~/.blood) on Linux or
# macOS. It overwrites any libduckdb already in /usr/local, so it is meant for CI and containers.
# On your own machine, use scripts/install-duckdb.sh, which does not.
set -eu

# The Blood pin lives in workspace.blood. Set BLOOD_VERSION to try another release.
root=$(cd "$(dirname "$0")/../.." && pwd)
BLOOD_VERSION=${BLOOD_VERSION:-$(sed -n 's/^ *toolchain: "\(.*\)"$/\1/p' "$root/workspace.blood")}
[ -n "$BLOOD_VERSION" ] || { echo "no toolchain pin in workspace.blood" >&2; exit 1; }

sh "$root/scripts/install-duckdb.sh" --force

work=$(mktemp -d)
cd "$work"
curl -fsSL --retry 5 --retry-all-errors -o install.sh "https://raw.githubusercontent.com/anomalyco/blood/v$BLOOD_VERSION/tools/install/install.sh"
sh install.sh --version "$BLOOD_VERSION"
