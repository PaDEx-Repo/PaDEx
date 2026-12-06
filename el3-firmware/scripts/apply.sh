#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPONENT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=../base.env
source "$COMPONENT_DIR/base.env"

TREE="${1:-}"
[[ -n "$TREE" ]] || { echo "Usage: $0 /path/to/trusted-firmware-a" >&2; exit 1; }
[[ -d "$TREE" ]] || { echo "ERROR: not a directory: $TREE" >&2; exit 1; }
[[ -f "$COMPONENT_DIR/patches/series" ]] || {
	echo "ERROR: missing $COMPONENT_DIR/patches/series" >&2
	exit 1
}

echo "Applying PaDEx EL3 patches"
echo "  base: $PATCH_BASE"
echo "  tree: $TREE"

while IFS= read -r patch; do
	[[ -z "$patch" ]] && continue
	if git -C "$TREE" apply --reverse --check "$COMPONENT_DIR/patches/$patch" >/dev/null 2>&1; then
		echo "  [skip] $patch (already applied)"
		continue
	fi
	echo "  [apply] $patch"
	git -C "$TREE" apply --check "$COMPONENT_DIR/patches/$patch"
	git -C "$TREE" apply "$COMPONENT_DIR/patches/$patch"
done < "$COMPONENT_DIR/patches/series"

echo "Done. Host protection-model tests: make -C tests/host/protection_model TF_A=$TREE test"
