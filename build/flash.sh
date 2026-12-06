#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
JOBS="${JOBS:-$(nproc)}"

[[ -d "$WORK/build" ]] || {
	echo "ERROR: $WORK/build not found; run ./build/bootstrap.sh and ./build/build-system.sh first" >&2
	exit 1
}

echo "[flash] flashing from $WORK/build"
make -C "$WORK/build" -j"$JOBS" flash
