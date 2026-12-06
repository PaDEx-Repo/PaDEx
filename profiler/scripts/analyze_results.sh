#!/bin/bash
# SPDX-License-Identifier: GPL-2.0

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BASE_DIR="$(dirname "$SCRIPT_DIR")"
ANALYSIS_DIR="${BASE_DIR}/analysis"


log() {
    printf '[%s] %s\n' "$(date '+%H:%M:%S')" "$*"
}

die() {
    printf 'ERROR: %s\n' "$*" >&2
    exit 1
}

usage() {
    echo "Usage: $0 <results_dir> [--no-plots]"
    echo ""
    echo "Analyzes profiler results collected on the target board."
    echo "Auto-detects GPU mode (JM/CSF) and parallel mode from metadata.txt."
    echo ""
    echo "Options:"
    echo "  --no-plots    Skip plot generation (no matplotlib required)"
    echo "  --csf         Force CSF mode (override auto-detection)"
    echo "  --parallel    Force parallel analysis (override auto-detection)"
    exit 1
}


RESULTS_DIR=""
NO_PLOTS=0
FORCE_CSF=""
FORCE_PARALLEL=""

for arg in "$@"; do
    case "$arg" in
        --no-plots)   NO_PLOTS=1 ;;
        --csf)        FORCE_CSF=1 ;;
        --parallel)   FORCE_PARALLEL=1 ;;
        -h|--help)    usage ;;
        -*)           die "Unknown option: $arg" ;;
        *)
            if [[ -z "$RESULTS_DIR" ]]; then
                RESULTS_DIR="$arg"
            else
                die "Unexpected argument: $arg"
            fi
            ;;
    esac
done

[[ -n "$RESULTS_DIR" ]] || usage
[[ -d "$RESULTS_DIR" ]] || die "Results directory not found: $RESULTS_DIR"


command -v python3 >/dev/null 2>&1 || die "python3 not found"
[[ -f "${ANALYSIS_DIR}/analyze.py" ]] || die "Analysis scripts not found at ${ANALYSIS_DIR}/"


METADATA="${RESULTS_DIR}/metadata.txt"
if [[ -f "${RESULTS_DIR}/sequence/metadata.txt" ]]; then
    METADATA="${RESULTS_DIR}/sequence/metadata.txt"
fi

CSF_FLAG=""
HAS_PARALLEL=0
HAS_SEQUENCE_DIR=0

[[ -d "${RESULTS_DIR}/sequence" ]] && HAS_SEQUENCE_DIR=1

if [[ -f "$METADATA" ]]; then
    if grep -q "^GPU Mode: CSF" "$METADATA" 2>/dev/null; then
        CSF_FLAG="--csf"
        log "Auto-detected: CSF GPU mode"
    else
        log "Auto-detected: JM GPU mode"
    fi

    if grep -q "^Parallel Mode: yes" "$METADATA" 2>/dev/null; then
        HAS_PARALLEL=1
        log "Auto-detected: parallel traces present"
    fi
else
    log "WARNING: No metadata.txt found, using defaults"
fi

if [[ "$HAS_SEQUENCE_DIR" -eq 1 ]]; then
    log "Auto-detected: nested layout (sequence/ + parallel-gX/)"
fi

if [[ -n "$FORCE_CSF" ]]; then
    CSF_FLAG="--csf"
    log "Forced: CSF mode"
fi

if [[ -n "$FORCE_PARALLEL" ]]; then
    HAS_PARALLEL=1
    log "Forced: parallel analysis"
fi

for _check in "${RESULTS_DIR}"/parallel "${RESULTS_DIR}"/parallel-g*; do
    [[ -d "$_check" ]] || continue
    if [[ -f "${_check}/parallel_all.trace" ]] || [[ -f "${_check}/parallel/parallel_all.trace" ]]; then
        HAS_PARALLEL=1
    fi
done


log "=== Consolidated Register + Job Commit Analysis ==="

python3 "${ANALYSIS_DIR}/analyze.py" "$RESULTS_DIR" --consolidated $CSF_FLAG


if [[ "$NO_PLOTS" -eq 0 ]]; then
    if python3 -c "import matplotlib" 2>/dev/null; then
        log ""
        log "=== Generating Plots ==="
        _viz_dir="$RESULTS_DIR"
        [[ "$HAS_SEQUENCE_DIR" -eq 1 ]] && _viz_dir="${RESULTS_DIR}/sequence"
        python3 "${ANALYSIS_DIR}/visualize.py" "$_viz_dir" $CSF_FLAG || true

        if [[ "$HAS_PARALLEL" -eq 1 ]]; then
            for pdir in "${RESULTS_DIR}"/parallel*; do
                [[ -d "$pdir" ]] || continue
                if [[ -f "${pdir}/parallel_all.trace" ]]; then
                    _resolved="$pdir"
                elif [[ -f "${pdir}/parallel/parallel_all.trace" ]]; then
                    _resolved="${pdir}/parallel"
                else
                    continue
                fi
                _pname=$(basename "$pdir")
                log ""
                log "=== Generating Parallel Contention Plots (${_pname}) ==="
                python3 "${ANALYSIS_DIR}/visualize.py" "$_viz_dir" --parallel --parallel-dir "$_resolved" $CSF_FLAG || true
            done
        fi
    else
        log ""
        log "WARNING: matplotlib not installed, skipping plots"
        log "  Install with: pip3 install matplotlib"
    fi
else
    log "Skipping plot generation (--no-plots)"
fi


PROBE_TRACE=""
for _candidate in "${RESULTS_DIR}/probe.trace" "${RESULTS_DIR}/sequence/probe.trace"; do
    if [[ -f "$_candidate" ]]; then
        PROBE_TRACE="$_candidate"
        break
    fi
done

if [[ -n "$PROBE_TRACE" ]]; then
    _count=$(grep -c '^[0-9]' "$PROBE_TRACE" 2>/dev/null || echo 0)
    if [[ "$_count" -gt 0 ]]; then
        log ""
        log "=== Parsing Probe Trace (${_count} events) ==="
        python3 "${ANALYSIS_DIR}/parse_trace.py" "$PROBE_TRACE" $CSF_FLAG
    fi
fi


log ""
log "=== Done ==="
log "Reports saved in: ${RESULTS_DIR}/"
ls "${RESULTS_DIR}"/report_*.txt 2>/dev/null | while read -r f; do
    log "  $(basename "$f")"
done
if [[ -d "${RESULTS_DIR}/plots" ]]; then
    _nplots=$(find "${RESULTS_DIR}/plots" -name "*.png" 2>/dev/null | wc -l)
    log "  plots/ (${_nplots} images)"
fi
