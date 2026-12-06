#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
TARGET="${TARGET:-jm}"
CROSS_COMPILE="${CROSS_COMPILE:-$WORK/toolchains/aarch64/bin/${TOOLCHAIN_TRIPLE}-}"

case "$TARGET" in
	jm)
		KDIR="${KDIR_JM:-$WORK/linux}"
		[[ -d "$KDIR" ]] || {
			echo "ERROR: kernel tree not found: $KDIR" >&2
			echo "Run ./build/bootstrap.sh first, or set KDIR_JM=..." >&2
			exit 1
		}
		make -C "$PADEX_ROOT/profiler" TARGET=jm KDIR_JM="$KDIR" \
			CROSS_COMPILE="$CROSS_COMPILE"
		;;
	csf)
		KDIR="${KDIR_CSF:-$WORK/linux-csf}"
		[[ -d "$KDIR" ]] || {
			echo "ERROR: CSF kernel tree not found: $KDIR" >&2
			echo "Set KDIR_CSF=/path/to/csf-kernel" >&2
			exit 1
		}
		make -C "$PADEX_ROOT/profiler" TARGET=csf KDIR_CSF="$KDIR" \
			CROSS_COMPILE="$CROSS_COMPILE"
		;;
	*)
		echo "ERROR: TARGET must be jm or csf" >&2
		exit 1
		;;
esac

if [[ "${WITH_WORKLOADS:-0}" -eq 1 ]]; then
	make -C "$PADEX_ROOT/profiler" workloads
fi

echo "[profiler] built $PADEX_ROOT/profiler/kmod/mmio_tracer.ko"
