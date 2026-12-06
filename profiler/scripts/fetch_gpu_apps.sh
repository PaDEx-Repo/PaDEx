#!/bin/bash
# SPDX-License-Identifier: GPL-2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BASE_DIR="$(dirname "$SCRIPT_DIR")"
PADEX_DIR="$(cd "$BASE_DIR/.." && pwd)"


BUILD_DIR="${BASE_DIR}/workloads/build"
BIN_DIR="${BASE_DIR}/workloads/bin"
DATA_DIR="${BASE_DIR}/workloads/data"

TOOLCHAIN_ROOT="${TOOLCHAIN_ROOT:-${PADEX_DIR}/build/optee/toolchains/aarch64}"
TARGET_TRIPLE="aarch64-none-linux-gnu"
SYSROOT="${TOOLCHAIN_ROOT}/${TARGET_TRIPLE}/libc"
CC_BIN="${TOOLCHAIN_ROOT}/bin/${TARGET_TRIPLE}-gcc"
CXX_BIN="${TOOLCHAIN_ROOT}/bin/${TARGET_TRIPLE}-g++"
READELF_BIN="${TOOLCHAIN_ROOT}/bin/${TARGET_TRIPLE}-readelf"

OPENCL_INC="${OPENCL_INC:-${PADEX_DIR}/env/OpenCL-Headers}"
OPENCL_LIB="${OPENCL_LIB:-${PADEX_DIR}/env/OpenCL-Library/linux}"

PADEX_STUB="${PADEX_STUB:-${PADEX_DIR}/opencl-stub}"

CFLAGS_CL="-DCL_TARGET_OPENCL_VERSION=120 -DCL_USE_DEPRECATED_OPENCL_1_2_APIS"
CC="${CC_BIN} --sysroot=${SYSROOT} ${CFLAGS_CL}"
CXX="${CXX_BIN} --sysroot=${SYSROOT} ${CFLAGS_CL}"

RODINIA_URL="${RODINIA_URL:-https://github.com/yuhc/gpu-rodinia/archive/9c10d3ea16ddba2ba057cc3951a9efc4c2cc18a4.tar.gz}"
RODINIA_DIR="${BUILD_DIR}/rodinia"

DEFAULT_JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
JOBS=${JOBS:-$DEFAULT_JOBS}


log() {
    printf '[%s] %s\n' "$(date '+%H:%M:%S')" "$*"
}

die() {
    printf 'ERROR: %s\n' "$*" >&2
    exit 1
}

while getopts "j:h" opt; do
    case $opt in
        j) JOBS="$OPTARG" ;;
        h) echo "Usage: $0 [-j jobs]"; exit 0 ;;
        *) echo "Usage: $0 [-j jobs]"; exit 1 ;;
    esac
done


preflight() {
    log "Preflight checks..."
    [[ -x "$CC_BIN" ]]  || die "Cross compiler not found: $CC_BIN"
    [[ -x "$CXX_BIN" ]] || die "Cross compiler not found: $CXX_BIN"
    [[ -d "$SYSROOT" ]] || die "Sysroot not found: $SYSROOT"
    [[ -f "${OPENCL_INC}/CL/cl.h" ]] || die "OpenCL headers not found: ${OPENCL_INC}/CL/cl.h"
    [[ -f "${OPENCL_LIB}/libOpenCL.so" ]] || die "OpenCL library not found: ${OPENCL_LIB}/libOpenCL.so"
    command -v wget >/dev/null 2>&1 || command -v curl >/dev/null 2>&1 || die "wget or curl required"
    log "  Compiler: $(${CC_BIN} --version | head -1)"
    log "  OpenCL headers: ${OPENCL_INC}"
    log "  OpenCL library: ${OPENCL_LIB}"
}

verify_aarch64() {
    local path="$1" desc="$2"
    local header
    header=$("$READELF_BIN" -h "$path" 2>/dev/null) || die "$desc is not a valid ELF: $path"
    echo "$header" | grep -q 'AArch64' || die "$desc is not AArch64: $path"
}

download() {
    local url="$1" dest="$2"
    if command -v wget >/dev/null 2>&1; then
        wget -q -O "$dest" "$url"
    else
        curl -sL -o "$dest" "$url"
    fi
}


fetch_rodinia() {
    log "=== Fetching Rodinia Benchmark Suite ==="

    mkdir -p "$BUILD_DIR"

    if [[ -d "$RODINIA_DIR" ]]; then
        log "Rodinia already downloaded at ${RODINIA_DIR}"
        return
    fi

    local tarball="${BUILD_DIR}/rodinia.tar.gz"
    log "Downloading Rodinia from ${RODINIA_URL}..."
    download "$RODINIA_URL" "$tarball"

    log "Extracting..."
    mkdir -p "$RODINIA_DIR"
    tar -xzf "$tarball" -C "$RODINIA_DIR" --strip-components=1
    rm -f "$tarball"

    log "Rodinia source at: ${RODINIA_DIR}"
    log "Available OpenCL benchmarks:"
    ls "${RODINIA_DIR}/opencl/" 2>/dev/null || true
}



UTIL_DIR="${RODINIA_DIR}/opencl/util"
COMMON_INC="-I${OPENCL_INC} -I${UTIL_DIR} -DTIMING"
COMMON_LINK="-L${OPENCL_LIB} -lOpenCL"

build_rodinia_gaussian() {
    local src="${RODINIA_DIR}/opencl/gaussian"
    local out="${BIN_DIR}/gaussian"

    [[ -d "$src" ]] || { log "SKIP: gaussian (source not found)"; return; }
    log "Building gaussian..."

    $CXX -O3 -g \
        "${src}/clutils.cpp" "${src}/gaussianElim.cpp" "${src}/utils.cpp" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -fopenmp -Wno-unused-result 2>&1 || { log "WARN: gaussian build failed"; return; }

    verify_aarch64 "$out" "gaussian"
    log "  gaussian -> $out"
}

build_rodinia_hotspot() {
    local src="${RODINIA_DIR}/opencl/hotspot"
    local out="${BIN_DIR}/hotspot"

    [[ -d "$src" ]] || { log "SKIP: hotspot (source not found)"; return; }
    log "Building hotspot..."

    $CC -O3 -g \
        "${src}/OpenCL_helper_library.c" "${src}/hotspot.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: hotspot build failed"; return; }

    verify_aarch64 "$out" "hotspot"
    log "  hotspot -> $out"
}

build_rodinia_lud() {
    local src="${RODINIA_DIR}/opencl/lud"
    local out="${BIN_DIR}/lud"

    [[ -d "${src}/ocl" ]] || { log "SKIP: lud (source not found)"; return; }
    log "Building lud..."

    $CXX -O3 -g \
        "${src}/ocl/lud.cpp" "${src}/common/common.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}/common" -I"${src}/ocl" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: lud build failed"; return; }

    verify_aarch64 "$out" "lud"
    log "  lud -> $out"
}

build_rodinia_nn() {
    local src="${RODINIA_DIR}/opencl/nn"
    local out="${BIN_DIR}/nn"

    [[ -d "$src" ]] || { log "SKIP: nn (source not found)"; return; }
    log "Building nn..."

    $CXX -O3 -g \
        "${src}/nearestNeighbor.cpp" "${src}/clutils.cpp" "${src}/utils.cpp" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -fopenmp -Wno-unused-result 2>&1 || { log "WARN: nn build failed"; return; }

    verify_aarch64 "$out" "nn"
    log "  nn -> $out"
}

build_rodinia_pathfinder() {
    local src="${RODINIA_DIR}/opencl/pathfinder"
    local out="${BIN_DIR}/pathfinder"

    [[ -d "$src" ]] || { log "SKIP: pathfinder (source not found)"; return; }
    log "Building pathfinder..."

    $CXX -O3 -g -std=c++14 \
        "${src}/main.cpp" "${src}/OpenCL.cpp" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: pathfinder build failed"; return; }

    verify_aarch64 "$out" "pathfinder"
    log "  pathfinder -> $out"
}

build_rodinia_lavaMD() {
    local src="${RODINIA_DIR}/opencl/lavaMD"
    local out="${BIN_DIR}/lavaMD"

    [[ -d "$src" ]] || { log "SKIP: lavaMD (source not found)"; return; }
    log "Building lavaMD..."

    local obj_dir="${BUILD_DIR}/lavaMD_obj"
    mkdir -p "$obj_dir"

    $CC -O3 -c "${src}/main.c" -o "${obj_dir}/main.o" \
        -I"${src}" 2>&1 || { log "WARN: lavaMD main.o failed"; return; }

    $CC -O3 -c "${src}/kernel/kernel_gpu_opencl_wrapper.c" \
        -o "${obj_dir}/kernel.o" \
        -I"${OPENCL_INC}" -I"${src}" -I"${UTIL_DIR}" -DTIMING 2>&1 || \
        { log "WARN: lavaMD kernel.o failed"; return; }

    $CC -O3 -c "${UTIL_DIR}/timing.c" -o "${obj_dir}/timing.o" \
        -I"${UTIL_DIR}" -I"${OPENCL_INC}" 2>&1 || { log "WARN: lavaMD timing.o failed"; return; }

    $CC -O3 -c "${src}/util/num/num.c" -o "${obj_dir}/num.o" 2>&1 || \
        { log "WARN: lavaMD num.o failed"; return; }

    $CC -O3 -c "${src}/util/timer/timer.c" -o "${obj_dir}/timer.o" 2>&1 || \
        { log "WARN: lavaMD timer.o failed"; return; }

    $CC -O3 -c "${src}/util/opencl/opencl.c" -o "${obj_dir}/opencl.o" \
        -I"${OPENCL_INC}" 2>&1 || { log "WARN: lavaMD opencl.o failed"; return; }

    $CC "${obj_dir}/main.o" "${obj_dir}/kernel.o" "${obj_dir}/timing.o" \
        "${obj_dir}/num.o" "${obj_dir}/timer.o" "${obj_dir}/opencl.o" \
        -o "$out" \
        -L"${OPENCL_LIB}" -lOpenCL -lm 2>&1 || { log "WARN: lavaMD link failed"; return; }

    verify_aarch64 "$out" "lavaMD"
    log "  lavaMD -> $out"
}

build_rodinia_bfs() {
    local src="${RODINIA_DIR}/opencl/bfs"
    local out="${BIN_DIR}/bfs"

    [[ -d "$src" ]] || { log "SKIP: bfs (source not found)"; return; }
    log "Building bfs..."

    $CXX -O3 -g -std=c++14 \
        "${src}/bfs.cpp" "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result -Wno-deprecated 2>&1 || { log "WARN: bfs build failed"; return; }

    verify_aarch64 "$out" "bfs"
    log "  bfs -> $out"
}

build_rodinia_nw() {
    local src="${RODINIA_DIR}/opencl/nw"
    local out="${BIN_DIR}/nw"

    [[ -d "$src" ]] || { log "SKIP: nw (source not found)"; return; }
    log "Building nw..."

    $CXX -O3 -g \
        "${src}/nw.c" "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: nw build failed"; return; }

    verify_aarch64 "$out" "nw"
    log "  nw -> $out"
}

build_rodinia_backprop() {
    local src="${RODINIA_DIR}/opencl/backprop"
    local out="${BIN_DIR}/backprop"

    [[ -d "$src" ]] || { log "SKIP: backprop (source not found)"; return; }
    log "Building backprop..."

    $CXX -O3 -g \
        "${src}/backprop_ocl.cpp" "${src}/backprop.c" \
        "${src}/imagenet.c" "${src}/facetrain.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: backprop build failed"; return; }

    verify_aarch64 "$out" "backprop"
    log "  backprop -> $out"
}

build_rodinia_btree() {
    local src="${RODINIA_DIR}/opencl/b+tree"
    local out="${BIN_DIR}/b+tree"

    [[ -d "$src" ]] || { log "SKIP: b+tree (source not found)"; return; }
    log "Building b+tree..."

    $CC -O3 -fcommon \
        "${src}/main.c" \
        "${src}/kernel/kernel_gpu_opencl_wrapper.c" \
        "${src}/kernel/kernel_gpu_opencl_wrapper_2.c" \
        "${src}/util/timer/timer.c" \
        "${src}/util/num/num.c" \
        "${src}/util/opencl/opencl.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: b+tree build failed"; return; }

    verify_aarch64 "$out" "b+tree"
    log "  b+tree -> $out"
}

build_rodinia_cfd() {
    local src="${RODINIA_DIR}/opencl/cfd"
    local out="${BIN_DIR}/cfd"

    [[ -d "$src" ]] || { log "SKIP: cfd (source not found)"; return; }
    log "Building cfd..."

    sed -i 's/if(file==NULL)/if(!file)/g' "${src}/euler3d.cpp" 2>/dev/null || true

    $CXX -O3 -std=c++14 \
        "${src}/euler3d.cpp" "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result -Wno-deprecated 2>&1 || { log "WARN: cfd build failed"; return; }

    verify_aarch64 "$out" "cfd"
    log "  cfd -> $out"
}

build_rodinia_dwt2d() {
    local src="${RODINIA_DIR}/opencl/dwt2d"
    local out="${BIN_DIR}/dwt2d"

    [[ -d "$src" ]] || { log "SKIP: dwt2d (source not found)"; return; }
    log "Building dwt2d..."

    $CXX -O3 -fsigned-char \
        "${src}/main.cpp" "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -DOUTPUT -Wno-narrowing -Wno-unused-result 2>&1 || \
        { log "WARN: dwt2d build failed"; return; }

    verify_aarch64 "$out" "dwt2d"
    log "  dwt2d -> $out"
}

build_rodinia_heartwall() {
    local src="${RODINIA_DIR}/opencl/heartwall"
    local out="${BIN_DIR}/heartwall"

    [[ -d "$src" ]] || { log "SKIP: heartwall (source not found)"; return; }
    log "Building heartwall..."

    $CC -O3 \
        "${src}/main.c" \
        "${src}/kernel/kernel_gpu_opencl_wrapper.c" \
        "${src}/util/avi/avilib.c" "${src}/util/avi/avimod.c" \
        "${src}/util/file/file.c" "${src}/util/timer/timer.c" \
        "${src}/util/opencl/opencl.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: heartwall build failed"; return; }

    verify_aarch64 "$out" "heartwall"
    log "  heartwall -> $out"
}

build_rodinia_hotspot3D() {
    local src="${RODINIA_DIR}/opencl/hotspot3D"
    local out="${BIN_DIR}/hotspot3D"

    [[ -d "$src" ]] || { log "SKIP: hotspot3D (source not found)"; return; }
    log "Building hotspot3D..."

    $CC -O3 \
        "${src}/3D.c" "${src}/CL_helper.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: hotspot3D build failed"; return; }

    verify_aarch64 "$out" "hotspot3D"
    log "  hotspot3D -> $out"
}

build_rodinia_hybridsort() {
    local src="${RODINIA_DIR}/opencl/hybridsort"
    local out="${BIN_DIR}/hybridsort"

    [[ -d "$src" ]] || { log "SKIP: hybridsort (source not found)"; return; }
    log "Building hybridsort..."

    $CC -std=c99 -O2 -fcommon \
        "${src}/hybridsort.c" "${src}/bucketsort.c" "${src}/mergesort.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: hybridsort build failed"; return; }

    verify_aarch64 "$out" "hybridsort"
    log "  hybridsort -> $out"
}

build_rodinia_kmeans() {
    local src="${RODINIA_DIR}/opencl/kmeans"
    local out="${BIN_DIR}/kmeans"

    [[ -d "$src" ]] || { log "SKIP: kmeans (source not found)"; return; }
    log "Building kmeans..."

    local bad_hdr="${src}/unistd.h"
    if [[ -f "$bad_hdr" ]]; then
        mv "$bad_hdr" "${bad_hdr}.bak"
    fi

    $CXX -O3 \
        "${src}/kmeans.cpp" "${src}/cluster.c" \
        "${src}/read_input.c" "${src}/kmeans_clustering.c" \
        "${src}/rmse.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result 2>&1 || { log "WARN: kmeans build failed"; }

    if [[ -f "${bad_hdr}.bak" ]]; then
        mv "${bad_hdr}.bak" "$bad_hdr"
    fi

    [[ -f "$out" ]] || return
    verify_aarch64 "$out" "kmeans"
    log "  kmeans -> $out"
}

build_rodinia_leukocyte() {
    local src="${RODINIA_DIR}/opencl/leukocyte"
    local out="${BIN_DIR}/leukocyte"

    [[ -d "${src}/OpenCL" ]] || { log "SKIP: leukocyte (source not found)"; return; }
    log "Building leukocyte (with meschach library)..."

    local mdir="${src}/meschach_lib"
    local obj_dir="${BUILD_DIR}/meschach_obj"
    mkdir -p "$obj_dir"

    if [[ ! -f "${mdir}/config.h" ]]; then
        cat > "${mdir}/config.h" << 'MCONF'
#define HAVE_MEMORY_H 1
#define HAVE_STRING_H 1
#define HAVE_STDLIB_H 1
#define HAVE_MATH_H 1
#define HAVE_MALLOC_H 1
MCONF
    fi

    local mfail=0
    for f in "${mdir}"/*.c; do
        local name
        name=$(basename "$f" .c)
        case "$name" in tut*|zt*) continue ;; esac
        ${CC_BIN} --sysroot="${SYSROOT}" -O2 -c "$f" -o "${obj_dir}/${name}.o" \
            -I"${mdir}" -DHAVE_CONFIG_H 2>/dev/null || mfail=$((mfail + 1))
    done

    if [[ "$mfail" -gt 0 ]]; then
        log "  WARNING: ${mfail} meschach files failed to compile"
    fi

    local ar_bin="${TOOLCHAIN_ROOT}/bin/${TARGET_TRIPLE}-ar"
    $ar_bin rcs "${obj_dir}/libmeschach.a" "${obj_dir}"/*.o 2>/dev/null

    local ldir="${src}/OpenCL"
    $CC -O3 -g \
        "${ldir}/detect_main.c" "${ldir}/avilib.c" \
        "${ldir}/find_ellipse.c" "${ldir}/find_ellipse_opencl.c" \
        "${ldir}/track_ellipse.c" "${ldir}/track_ellipse_opencl.c" \
        "${ldir}/misc_math.c" "${ldir}/OpenCL_helper_library.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${mdir}" -I"${ldir}" ${COMMON_LINK} \
        -L"${obj_dir}" -lmeschach -lm \
        -Wno-unused-result 2>&1 || { log "WARN: leukocyte build failed"; return; }

    verify_aarch64 "$out" "leukocyte"
    log "  leukocyte -> $out"
}

build_rodinia_myocyte() {
    local src="${RODINIA_DIR}/opencl/myocyte"
    local out="${BIN_DIR}/myocyte"

    [[ -d "$src" ]] || { log "SKIP: myocyte (source not found)"; return; }
    log "Building myocyte..."

    $CC -O3 \
        "${src}/main.c" \
        "${src}/kernel/kernel_gpu_opencl_wrapper.c" \
        "${src}/util/file/file.c" "${src}/util/num/num.c" \
        "${src}/util/timer/timer.c" "${src}/util/opencl/opencl.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: myocyte build failed"; return; }

    verify_aarch64 "$out" "myocyte"
    log "  myocyte -> $out"
}

build_rodinia_particlefilter() {
    local src="${RODINIA_DIR}/opencl/particlefilter"
    local out="${BIN_DIR}/particlefilter"

    [[ -d "$src" ]] || { log "SKIP: particlefilter (source not found)"; return; }
    log "Building particlefilter..."

    $CXX -O2 \
        "${src}/ex_particle_OCL_single_seq.cpp" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: particlefilter build failed"; return; }

    verify_aarch64 "$out" "particlefilter"
    log "  particlefilter -> $out"
}

build_rodinia_srad() {
    local src="${RODINIA_DIR}/opencl/srad"
    local out="${BIN_DIR}/srad"

    [[ -d "$src" ]] || { log "SKIP: srad (source not found)"; return; }
    log "Building srad..."

    $CC -O3 \
        "${src}/main.c" \
        "${src}/kernel/kernel_gpu_opencl_wrapper.c" \
        "${src}/util/graphics/graphics.c" "${src}/util/graphics/resize.c" \
        "${src}/util/timer/timer.c" "${src}/util/opencl/opencl.c" \
        "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -lm -Wno-unused-result 2>&1 || { log "WARN: srad build failed"; return; }

    verify_aarch64 "$out" "srad"
    log "  srad -> $out"
}

build_rodinia_streamcluster() {
    local src="${RODINIA_DIR}/opencl/streamcluster"
    local out="${BIN_DIR}/streamcluster"

    [[ -d "$src" ]] || { log "SKIP: streamcluster (source not found)"; return; }
    log "Building streamcluster..."

    $CXX -O3 -std=c++14 \
        "${src}/streamcluster.cpp" "${UTIL_DIR}/timing.c" \
        -o "$out" \
        ${COMMON_INC} -I"${src}" ${COMMON_LINK} \
        -Wno-unused-result -Wno-deprecated 2>&1 || \
        { log "WARN: streamcluster build failed"; return; }

    verify_aarch64 "$out" "streamcluster"
    log "  streamcluster -> $out"
}

build_all_rodinia() {
    log "=== Building Rodinia OpenCL Benchmarks ==="

    build_rodinia_gaussian
    build_rodinia_hotspot
    build_rodinia_lud
    build_rodinia_nn
    build_rodinia_pathfinder
    build_rodinia_lavaMD
    build_rodinia_bfs
    build_rodinia_nw

    build_rodinia_backprop
    build_rodinia_btree
    build_rodinia_cfd
    build_rodinia_dwt2d
    build_rodinia_heartwall
    build_rodinia_hotspot3D
    build_rodinia_hybridsort
    build_rodinia_kmeans
    build_rodinia_leukocyte
    build_rodinia_myocyte
    build_rodinia_particlefilter
    build_rodinia_srad
    build_rodinia_streamcluster

}


build_cl_membw() {
    log "=== Building cl_membw (memory bandwidth test) ==="

    local src="${BUILD_DIR}/cl_membw.c"
    local out="${BIN_DIR}/cl_membw"

    cat > "$src" << 'CLMEM_SRC'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CL/cl.h>

#define BUF_SIZE (64 * 1024 * 1024)

static const char copy_kernel[] =
"__kernel void copy(__global float *dst, __global const float *src, int n) {\n"
"    int i = get_global_id(0);\n"
"    if (i < n) dst[i] = src[i];\n"
"}\n";

static const char scale_kernel[] =
"__kernel void scale(__global float *dst, __global const float *src,\n"
"                    float scalar, int n) {\n"
"    int i = get_global_id(0);\n"
"    if (i < n) dst[i] = scalar * src[i];\n"
"}\n";

static const char add_kernel[] =
"__kernel void add(__global float *dst, __global const float *a,\n"
"                  __global const float *b, int n) {\n"
"    int i = get_global_id(0);\n"
"    if (i < n) dst[i] = a[i] + b[i];\n"
"}\n";

struct benchmark {
    const char *name;
    const char *src;
    const char *kernel_name;
    int nbufs;
    double bytes_factor;
};

static const struct benchmark benchmarks[] = {
    {"Copy",  copy_kernel,  "copy",  1, 2.0},
    {"Scale", scale_kernel, "scale", 1, 2.0},
    {"Add",   add_kernel,   "add",   2, 3.0},
};

static void run_benchmark(cl_context ctx, cl_command_queue queue,
                           cl_device_id device, const struct benchmark *bm)
{
    cl_int err;
    int n = BUF_SIZE / (int)sizeof(float);
    size_t global = (size_t)n;
    float *h_buf;
    int i;

    h_buf = (float *)malloc(BUF_SIZE);
    for (i = 0; i < n; i++) h_buf[i] = (float)i;

    cl_mem bufs[3];
    bufs[0] = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                             BUF_SIZE, h_buf, &err);
    bufs[1] = clCreateBuffer(ctx, CL_MEM_WRITE_ONLY, BUF_SIZE, NULL, &err);
    if (bm->nbufs > 1)
        bufs[2] = clCreateBuffer(ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                 BUF_SIZE, h_buf, &err);

    cl_program program = clCreateProgramWithSource(ctx, 1, &bm->src, NULL, &err);
    clBuildProgram(program, 1, &device, NULL, NULL, NULL);
    cl_kernel kernel = clCreateKernel(program, bm->kernel_name, &err);

    if (strcmp(bm->kernel_name, "copy") == 0) {
        clSetKernelArg(kernel, 0, sizeof(cl_mem), &bufs[1]);
        clSetKernelArg(kernel, 1, sizeof(cl_mem), &bufs[0]);
        clSetKernelArg(kernel, 2, sizeof(int), &n);
    } else if (strcmp(bm->kernel_name, "scale") == 0) {
        float scalar = 3.0f;
        clSetKernelArg(kernel, 0, sizeof(cl_mem), &bufs[1]);
        clSetKernelArg(kernel, 1, sizeof(cl_mem), &bufs[0]);
        clSetKernelArg(kernel, 2, sizeof(float), &scalar);
        clSetKernelArg(kernel, 3, sizeof(int), &n);
    } else {
        clSetKernelArg(kernel, 0, sizeof(cl_mem), &bufs[1]);
        clSetKernelArg(kernel, 1, sizeof(cl_mem), &bufs[0]);
        clSetKernelArg(kernel, 2, sizeof(cl_mem), &bufs[2]);
        clSetKernelArg(kernel, 3, sizeof(int), &n);
    }

    for (i = 0; i < 3; i++)
        clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &global, NULL, 0, NULL, NULL);
    clFinish(queue);

    printf("%-8s (%d MB): ", bm->name, (int)(BUF_SIZE / (1024*1024)));
    fflush(stdout);

    cl_event event;
    double total_gbps = 0;
    int runs = 10;
    for (i = 0; i < runs; i++) {
        clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &global, NULL, 0, NULL, &event);
        clFinish(queue);
        cl_ulong t_start, t_end;
        clGetEventProfilingInfo(event, CL_PROFILING_COMMAND_START,
                                sizeof(t_start), &t_start, NULL);
        clGetEventProfilingInfo(event, CL_PROFILING_COMMAND_END,
                                sizeof(t_end), &t_end, NULL);
        double gbps = (bm->bytes_factor * BUF_SIZE) / (double)(t_end - t_start);
        total_gbps += gbps;
        clReleaseEvent(event);
    }
    printf("%.2f GB/s (avg %d runs)\n", total_gbps / runs, runs);

    clReleaseKernel(kernel);
    clReleaseProgram(program);
    clReleaseMemObject(bufs[0]);
    clReleaseMemObject(bufs[1]);
    if (bm->nbufs > 1) clReleaseMemObject(bufs[2]);
    free(h_buf);
}

int main(void)
{
    cl_platform_id platform;
    cl_device_id device;
    cl_int err;
    char name[256];

    clGetPlatformIDs(1, &platform, NULL);
    clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 1, &device, NULL);
    clGetDeviceInfo(device, CL_DEVICE_NAME, sizeof(name), name, NULL);
    printf("Device: %s\n", name);

    cl_context ctx = clCreateContext(NULL, 1, &device, NULL, NULL, &err);
    cl_command_queue queue = clCreateCommandQueue(ctx, device,
                                                  CL_QUEUE_PROFILING_ENABLE, &err);

    printf("\n=== GPU Memory Bandwidth ===\n");
    size_t i;
    for (i = 0; i < sizeof(benchmarks)/sizeof(benchmarks[0]); i++)
        run_benchmark(ctx, queue, device, &benchmarks[i]);

    clReleaseCommandQueue(queue);
    clReleaseContext(ctx);
    return 0;
}
CLMEM_SRC

    $CC -O2 -o "$out" "$src" \
        -I"${OPENCL_INC}" -L"${OPENCL_LIB}" -lOpenCL 2>&1 || {
        log "WARN: cl_membw build failed"
        return
    }

    verify_aarch64 "$out" "cl_membw"
    log "  cl_membw -> $out"
}

build_cl_compute() {
    log "=== Building cl_compute (compute throughput test) ==="

    local src="${BUILD_DIR}/cl_compute.c"
    local out="${BIN_DIR}/cl_compute"

    cat > "$src" << 'CLCOMP_SRC'
#include <stdio.h>
#include <stdlib.h>
#include <CL/cl.h>

#define N (1024 * 1024)

static const char *compute_kernel =
"__kernel void compute(__global float *data, int iterations) {\n"
"    int i = get_global_id(0);\n"
"    float x = data[i];\n"
"    for (int j = 0; j < iterations; j++) {\n"
"        x = x * 1.0001f + 0.0001f;\n"
"        x = x * 0.9999f - 0.0001f;\n"
"    }\n"
"    data[i] = x;\n"
"}\n";

int main(void)
{
    cl_platform_id platform;
    cl_device_id device;
    cl_int err;
    char name[256];
    int iterations[] = {10, 100, 1000};
    int t;

    clGetPlatformIDs(1, &platform, NULL);
    clGetDeviceIDs(platform, CL_DEVICE_TYPE_GPU, 1, &device, NULL);
    clGetDeviceInfo(device, CL_DEVICE_NAME, sizeof(name), name, NULL);
    printf("Device: %s\n\n", name);

    cl_context ctx = clCreateContext(NULL, 1, &device, NULL, NULL, &err);
    cl_command_queue queue = clCreateCommandQueue(ctx, device,
                                                  CL_QUEUE_PROFILING_ENABLE, &err);

    float *h_data = (float *)malloc(N * sizeof(float));
    int i;
    for (i = 0; i < N; i++) h_data[i] = (float)i / N;

    cl_mem d_data = clCreateBuffer(ctx, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR,
                                    N * sizeof(float), h_data, &err);

    cl_program program = clCreateProgramWithSource(ctx, 1, &compute_kernel, NULL, &err);
    clBuildProgram(program, 1, &device, NULL, NULL, NULL);
    cl_kernel kernel = clCreateKernel(program, "compute", &err);

    clSetKernelArg(kernel, 0, sizeof(cl_mem), &d_data);

    size_t global = N;

    printf("=== GPU Compute Throughput ===\n");
    for (t = 0; t < 3; t++) {
        int iters = iterations[t];
        clSetKernelArg(kernel, 1, sizeof(int), &iters);

        clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &global, NULL, 0, NULL, NULL);
        clFinish(queue);

        cl_event event;
        clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &global, NULL, 0, NULL, &event);
        clFinish(queue);

        cl_ulong t_start, t_end;
        clGetEventProfilingInfo(event, CL_PROFILING_COMMAND_START,
                                sizeof(t_start), &t_start, NULL);
        clGetEventProfilingInfo(event, CL_PROFILING_COMMAND_END,
                                sizeof(t_end), &t_end, NULL);

        double ms = (double)(t_end - t_start) / 1e6;
        double gflops = (2.0 * iters * N) / (double)(t_end - t_start);
        printf("  iters=%4d: %.2f ms, %.2f GFLOPS\n", iters, ms, gflops);
        clReleaseEvent(event);
    }

    clReleaseKernel(kernel);
    clReleaseProgram(program);
    clReleaseMemObject(d_data);
    clReleaseCommandQueue(queue);
    clReleaseContext(ctx);
    free(h_data);
    return 0;
}
CLCOMP_SRC

    $CC -O2 -o "$out" "$src" \
        -I"${OPENCL_INC}" -L"${OPENCL_LIB}" -lOpenCL 2>&1 || {
        log "WARN: cl_compute build failed"
        return
    }

    verify_aarch64 "$out" "cl_compute"
    log "  cl_compute -> $out"
}


extract_data() {
    log "=== Extracting Rodinia Benchmark Data ==="

    if [[ -d "$DATA_DIR" ]] && [[ "$(ls -A "$DATA_DIR" 2>/dev/null)" ]]; then
        log "Data directory already populated at ${DATA_DIR}"
        return
    fi

    local tarball=""
    for candidate in \
        "${BASE_DIR}/rodinia-3.1-data.tar.gz" \
        "${BASE_DIR}/workloads/rodinia-3.1-data.tar.gz" \
        "${BUILD_DIR}/rodinia-3.1-data.tar.gz"; do
        if [[ -f "$candidate" ]]; then
            tarball="$candidate"
            break
        fi
    done

    if [[ -z "$tarball" ]]; then
        die "rodinia-3.1-data.tar.gz not found. Place it in ${BASE_DIR}/ or ${BUILD_DIR}/"
    fi

    log "Extracting ${tarball} -> ${DATA_DIR}/"
    mkdir -p "$DATA_DIR"
    tar -xzf "$tarball" -C "$DATA_DIR" --strip-components=1
    log "Data extraction complete"
    ls "${DATA_DIR}/" 2>/dev/null

    if [[ ! -e "${RODINIA_DIR}/data" ]]; then
        ln -sfn "../../data" "${RODINIA_DIR}/data"
        log "  Created symlink: rodinia/data -> ../../data"
    fi
}


generate_workloads_conf() {
    log "=== Generating workloads.conf ==="

    local conf="${BASE_DIR}/workloads/workloads.conf"
    local data_dir="\${BASE_DIR}/workloads/data"
    local bin_dir="\${BASE_DIR}/workloads/bin"

    cat > "$conf" << 'CONF_EOF'

CONF_EOF

    for bin in "$BIN_DIR"/*; do
        [[ -f "$bin" ]] || continue
        [[ -x "$bin" ]] || continue
        local name
        name=$(basename "$bin")
        [[ "$name" == "kernels" ]] && continue

        local timeout=120
        local cmd="${bin_dir}/${name}"

        local src_dir="\${BASE_DIR}/workloads/build/rodinia/opencl/${name}"

        case "$name" in
            backprop)
                cmd="cd ${src_dir} && ${cmd} -n 4194304 -p 0 -d 0"
                ;;
            bfs)
                cmd="cd ${src_dir} && ${cmd} ${data_dir}/bfs/graph1MW_6.txt -p 0 -d 0"
                ;;
            b+tree)
                cmd="cd ${src_dir} && ${cmd} file ${data_dir}/b+tree/mil.txt command ${data_dir}/b+tree/command.txt -p 0 -d 0"
                ;;
            cfd)
                cmd="cd ${src_dir} && ${cmd} ${data_dir}/cfd/missile.domn.0.2M -p 0 -d 0"
                ;;
            dwt2d)
                cmd="cd ${src_dir} && ${cmd} -i ${data_dir}/dwt2d -D 512x512 -f -5 -l 3 -p 0 -d 0 192.bmp"
                ;;
            gaussian)
                cmd="cd ${src_dir} && ${cmd} -s 2048 -p 0 -d 0"
		timeout=240
                ;;
            heartwall)
                if [[ ! -f "${DATA_DIR}/heartwall/test.avi" ]]; then
                    continue
                fi
                cmd="cd ${src_dir} && ${cmd} -f ${data_dir}/heartwall/test.avi -i ${data_dir}/heartwall/input.txt -n 20 -p 0 -d 0"
                ;;
            hotspot)
                cmd="cd ${src_dir} && ${cmd} 1024 4 10000 ${data_dir}/hotspot/temp_1024 ${data_dir}/hotspot/power_1024 output.txt -p 0 -d 0"
		timeout=240
                ;;
            hotspot3D)
                cmd="cd ${src_dir} && ${cmd} -n 512 -l 8 -i 500 -f ${data_dir}/hotspot3D/power_512x8 ${data_dir}/hotspot3D/temp_512x8 output.txt -p 0 -d 0"
                ;;
            hybridsort)
                cmd="cd ${src_dir} && ${cmd} r -p 0 -d 0"
                timeout=120
                ;;
            kmeans)
                cmd="cd ${src_dir} && ${cmd} -o -i ${data_dir}/kmeans/100 -p 0 -d 0"
                timeout=120
                ;;
            lavaMD)
                cmd="cd ${src_dir} && ${cmd} -boxes1d 10 -p 0 -d 0"
                ;;
            leukocyte)
                if [[ ! -f "${DATA_DIR}/leukocyte/testfile.avi" ]]; then
                    continue
                fi
                cmd="cd ${src_dir} && ${cmd} ${data_dir}/leukocyte/testfile.avi 100"
                ;;
            lud)
                cmd="cd ${src_dir} && ${cmd} -s 2048 -p 0 -d 0"
                ;;
            myocyte)
                cmd="cd ${src_dir} && ${cmd} -time 5 -r ${data_dir}/myocyte -p 0 -d 0"
                ;;
            nn)
                cmd="cd ${src_dir} && ${cmd} ${data_dir}/nn/filelist.txt -r 50 -lat 30 -lng 90 -q -t -f ${data_dir}/nn -p 0 -d 0"
                timeout=60
                ;;
            nw)
                cmd="cd ${src_dir} && ${cmd} 2048 10 nw.cl -p 0 -d 0"
                ;;
            particlefilter)
                cmd="cd ${src_dir} && ${cmd} -x 128 -y 128 -z 10 -np 10000 -p 0 -d 0"
                ;;
            pathfinder)
                cmd="cd ${src_dir} && ${cmd} -c 100000 -r 100 -h 20 -p 0 -d 0"
                timeout=60
                ;;
            srad)
                cmd="cd ${src_dir} && ${cmd} -n 1000 -l 0.5 -s 502 458 -p 0 -d 0"
                ;;
            streamcluster)
                cmd="cd ${src_dir} && ${cmd} 10 20 256 65536 65536 1000 none output.txt 1 -p 0 -d 0"
                ;;
            cl_membw|cl_compute)
                timeout=60
                ;;
        esac

        echo "${name} | ${cmd} | ${timeout}" >> "$conf"
    done

    log "  Wrote: ${conf}"
}


report() {
    log ""
    log "=== Build Results ==="
    local count=0
    for bin in "$BIN_DIR"/*; do
        [[ -f "$bin" && -x "$bin" ]] || continue
        local name
        name=$(basename "$bin")
        [[ "$name" == "kernels" ]] && continue
        local size
        size=$(stat -c%s "$bin" 2>/dev/null || stat -f%z "$bin" 2>/dev/null || echo "?")
        printf '  %-20s %10s bytes\n' "$name" "$size"
        count=$((count + 1))
    done
    log "Total: ${count} workloads built"
}


main() {
    log "=== PaDEx Workload Fetcher ==="
    log "Toolchain: ${TOOLCHAIN_ROOT}"
    log "OpenCL:    ${OPENCL_INC} / ${OPENCL_LIB}"
    log "Output:    ${BIN_DIR}"

    mkdir -p "$BIN_DIR" "$BUILD_DIR"

    preflight
    fetch_rodinia
    build_all_rodinia
    build_cl_membw
    build_cl_compute
    extract_data
    generate_workloads_conf
    report

    log "=== Done ==="
}

main "$@"
