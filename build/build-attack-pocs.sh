#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
KDIR="${KDIR:-$WORK/linux}"
KDIR_BASELINE="${KDIR_BASELINE:-$KDIR}"
KDIR_COMPARE="${KDIR_COMPARE:-$KDIR}"
CROSS_COMPILE="${CROSS_COMPILE:-$WORK/toolchains/aarch64/bin/${TOOLCHAIN_TRIPLE}-}"

for tree in "$KDIR_BASELINE" "$KDIR_COMPARE"; do
	[[ -d "$tree" ]] || {
		echo "ERROR: kernel tree not found: $tree" >&2
		echo "Run ./build/bootstrap.sh first, or set KDIR_BASELINE/KDIR_COMPARE" >&2
		exit 1
	}
done

echo "[pocs] kernel modules"
make -C "$PADEX_ROOT/attack-pocs" kmod \
	KDIR_BASELINE="$KDIR_BASELINE" \
	KDIR_COMPARE="$KDIR_COMPARE" \
	CROSS_COMPILE="$CROSS_COMPILE"

echo "[pocs] soft-stop observer"
make -C "$PADEX_ROOT/attack-pocs" user-kprobe \
	KDIR_BASELINE="$KDIR_BASELINE" \
	KDIR_COMPARE="$KDIR_COMPARE" \
	CROSS_COMPILE="$CROSS_COMPILE"

if [[ -n "${OPENCL_ROOT:-}" ]]; then
	echo "[pocs] user-space OpenCL victim (OPENCL_ROOT=$OPENCL_ROOT)"
	make -C "$PADEX_ROOT/attack-pocs/user-poc" \
		OPENCL_ROOT="$OPENCL_ROOT" \
		CROSS_COMPILE="$CROSS_COMPILE"
else
	echo "[pocs] OPENCL_ROOT not set; skipping the user-space victim"
fi

cat <<EOF

Attack PoCs built under $PADEX_ROOT/attack-pocs:
  kmod-poc/mali_mmio_poc_{baseline,compare}.ko
  user-poc/kprobe-kmod/mali_softstop_kprobe_{baseline,compare}.ko
  user-poc/build/mali_user_poc            (only with OPENCL_ROOT)

Run on the target with:
  scp -r attack-pocs root@hikey960:/root/
  ssh root@hikey960 'cd /root/attack-pocs && ./test_all_attacks.sh'
EOF
