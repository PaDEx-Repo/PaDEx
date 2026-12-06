#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PADEX_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
# shellcheck source=versions.env
source "$SCRIPT_DIR/versions.env"

WORK="${PADEX_WORK:-$PADEX_ROOT/build/optee}"
DDK_DIR="${MALI_DDK_DIR:-$PADEX_ROOT/build/ddk}"
SYNC=0
SKIP_TOOLCHAINS=0

usage() {
	cat <<'EOF'
Usage: ./build/bootstrap.sh [options]

  --sync             run `repo sync` even if build/optee/.repo exists
  --no-toolchains    skip `make toolchains` (use an existing toolchain)
  --ddk PATH         use a local Mali DDK tarball
  -h, --help         show this help

Environment overrides:
  PADEX_WORK         build root (default: build/optee)
  MALI_DDK_TARBALL   local DDK tarball
  MALI_DDK_SHA256    expected sha256, or SKIP
EOF
}

log() { printf '[bootstrap] %s\n' "$*"; }
die() { printf '[bootstrap] ERROR: %s\n' "$*" >&2; exit 1; }

download() {
	local url="$1" out="$2"
	log "downloading $url"
	mkdir -p "$(dirname "$out")"
	if command -v wget >/dev/null 2>&1; then
		wget -O "$out" "$url"
	elif command -v curl >/dev/null 2>&1; then
		curl -L --fail -o "$out" "$url"
	else
		die "wget or curl is required"
	fi
}

apply_series() {
	local tree="$1" dir="$2" label="$3" patch
	[[ -d "$tree" ]] || die "$label tree not found: $tree"
	[[ -f "$dir/series" ]] || die "missing $label series: $dir/series"

	while IFS= read -r patch; do
		[[ -z "$patch" ]] && continue
		if git -C "$tree" apply --reverse --check "$dir/$patch" >/dev/null 2>&1; then
			log "$label: $patch already applied"
			continue
		fi
		log "$label: applying $patch"
		git -C "$tree" apply --check "$dir/$patch" ||
			die "$label: $patch does not apply; check the base version"
		git -C "$tree" apply "$dir/$patch"
	done < "$dir/series"
}

while [[ $# -gt 0 ]]; do
	case "$1" in
		--sync) SYNC=1; shift ;;
		--no-toolchains) SKIP_TOOLCHAINS=1; shift ;;
		--ddk)
			[[ $# -ge 2 ]] || die "--ddk needs a path"
			MALI_DDK_TARBALL="$2"
			shift 2
			;;
		-h|--help) usage; exit 0 ;;
		*) die "unknown option: $1 (try --help)" ;;
	esac
done

command -v git >/dev/null || die "git is required"
command -v make >/dev/null || die "make is required"
command -v python3 >/dev/null || die "python3 is required"
command -v tar >/dev/null || die "tar is required"
command -v repo >/dev/null || die "repo is required (https://gerrit.googlesource.com/git-repo/)"

mkdir -p "$WORK" "$DDK_DIR"

if [[ ! -d "$WORK/.repo" ]]; then
	log "initializing OP-TEE manifest ($OPTEE_MANIFEST_BRANCH)"
	repo init -u "$OPTEE_MANIFEST_URL" -m "$OPTEE_MANIFEST_XML" -b "$OPTEE_MANIFEST_BRANCH"
	repo sync -c --fetch-submodules -j"$(nproc)"
elif [[ "$SYNC" -eq 1 ]]; then
	log "syncing existing OP-TEE checkout"
	repo sync -c --fetch-submodules -j"$(nproc)"
else
	log "using existing checkout at $WORK (use --sync to update)"
fi

if [[ -d "$WORK/.repo/manifests/.git" ]]; then
	actual="$(git -C "$WORK/.repo/manifests" rev-parse HEAD)"
	if [[ "$actual" != "$OPTEE_MANIFEST_COMMIT" ]]; then
		log "WARNING: manifest commit $actual != pinned $OPTEE_MANIFEST_COMMIT"
		log "         the pinned artifact was built with $OPTEE_MANIFEST_COMMIT"
	fi
fi

if [[ "$SKIP_TOOLCHAINS" -eq 0 ]]; then
	log "building the AArch64 toolchain (this can take a while)"
	make -C "$WORK/build" -j2 toolchains
fi

ddk_tar="${MALI_DDK_TARBALL:-}"
if [[ -z "$ddk_tar" ]]; then
	ddk_tar="$DDK_DIR/$MALI_DDK_TARBALL_NAME"
	if [[ ! -f "$ddk_tar" ]]; then
		log "Mali DDK is not in $DDK_DIR"
		log "download it from ARM or pass --ddk /path/to/$MALI_DDK_TARBALL_NAME"
		download "$MALI_DDK_URL" "$ddk_tar"
	fi
fi
[[ -f "$ddk_tar" ]] || die "DDK tarball not found: $ddk_tar"

if [[ -n "${MALI_DDK_SHA256:-}" && "${MALI_DDK_SHA256}" != "SKIP" ]]; then
	log "verifying DDK sha256"
	echo "$MALI_DDK_SHA256  $ddk_tar" | sha256sum -c -
else
	log "WARNING: MALI_DDK_SHA256 is empty; skipping DDK checksum verification"
fi

extract_dir="$DDK_DIR/extracted"
if [[ ! -d "$extract_dir" ]]; then
	mkdir -p "$extract_dir"
	log "extracting $ddk_tar"
	tar -xf "$ddk_tar" -C "$extract_dir"
fi

kernel_src="$(find "$extract_dir" -type d -path '*/driver/product/kernel' -print -quit)"
[[ -n "$kernel_src" ]] || die "could not find driver/product/kernel in the DDK tarball"
log "overlaying Mali DDK kernel driver into $WORK/linux"
cp -a "$kernel_src"/. "$WORK/linux/"

apply_series "$WORK/linux" "$PADEX_ROOT/el1-driver/patches" "EL1"
apply_series "$WORK/trusted-firmware-a" "$PADEX_ROOT/el3-firmware/patches" "EL3"

cp "$PADEX_ROOT/el1-driver/configs/padex-prototype.conf" "$WORK/linux/padex.conf"
log "installed el1-driver/configs/padex-prototype.conf as linux/padex.conf"

cat <<EOF

Bootstrap complete.

  OP-TEE tree : $WORK
  Linux       : $WORK/linux
  TF-A        : $WORK/trusted-firmware-a

Next:
  ./build/build-system.sh          # build images
  ./build/build-profiler.sh        # build profiler/kmod/mmio_tracer.ko
  ./build/build-attack-pocs.sh     # build attack PoCs
  ./build/flash.sh                 # flash the HiKey960

For profiler-only work on an unpatched kernel, use
  el1-driver/configs/padex-profiler.conf
instead of the prototype config.
EOF
