#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
JOBS="${JOBS:-$(nproc)}"

[[ -d "$WORK/build" ]] || {
	echo "ERROR: $WORK/build not found; run ./build/bootstrap.sh first" >&2
	exit 1
}
[[ -f "$WORK/linux/padex.conf" ]] || {
	echo "ERROR: $WORK/linux/padex.conf missing; run ./build/bootstrap.sh first" >&2
	exit 1
}

cp "$PADEX_ROOT/el1-driver/configs/padex-prototype.conf" "$WORK/linux/padex.conf"

echo "[build] building OP-TEE/TF-A/Linux in $WORK/build with -j$JOBS"
make -C "$WORK/build" -j"$JOBS"

cat <<EOF

System images are in $WORK/build/out (and $WORK/out-br for Buildroot).
Flash with:
  ./build/flash.sh
EOF
