#!/bin/sh
# Deploys one backend function with the current git SHA in BUILD_SHA (shown by /healthz).
#   backend/ship.sh telemnyx-ingest
# telnyx.toml keeps BUILD_SHA = "dev" in git; it's set only for the ship, then put back.
set -e
cd "$(dirname "$0")/$1"
sha=$(git rev-parse --short HEAD)
if [ -n "$(git status --porcelain -- . ../shared)" ]; then
    sha="$sha-dirty"
fi
cp telnyx.toml telnyx.toml.bak
trap 'mv telnyx.toml.bak telnyx.toml' EXIT
sed -i.tmp "s/^BUILD_SHA = \"dev\"/BUILD_SHA = \"$sha\"/" telnyx.toml && rm -f telnyx.toml.tmp
telnyx-edge ship
