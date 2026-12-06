#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
fail=0

echo "[check] Python syntax/compile"
python3 -m compileall -q "$PADEX_ROOT/profiler/analysis"

echo "[check] profiler parse smoke test"
python3 "$PADEX_ROOT/profiler/tests/test_parse.py"

echo "[check] shell syntax"
while IFS= read -r -d '' script; do
	bash -n "$script" || fail=1
done < <(find "$PADEX_ROOT" -type f -name '*.sh' -print0)

if command -v shellcheck >/dev/null 2>&1; then
	echo "[check] shellcheck"
	# shellcheck disable=SC2046
	shellcheck -x --severity=warning --exclude=SC1091 \
		"$PADEX_ROOT"/build/*.sh \
		"$PADEX_ROOT"/profiler/scripts/*.sh \
		"$PADEX_ROOT"/attack-pocs/test_all_attacks.sh || fail=1
else
	echo "[check] shellcheck not installed; skipping"
fi

if [[ -d "$WORK/trusted-firmware-a" ]]; then
	echo "[check] host protection-model tests"
	make -C "$PADEX_ROOT/tests/host/protection_model" \
		TF_A="$WORK/trusted-firmware-a" test || fail=1
else
	echo "[check] bootstrapped TF-A tree not found; skipping host tests"
	echo "        run ./build/bootstrap.sh first for the full check"
fi

if [[ "$fail" -ne 0 ]]; then
	echo "[check] FAILED" >&2
	exit 1
fi
echo "[check] OK"
