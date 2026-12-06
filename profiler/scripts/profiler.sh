#!/bin/sh
# SPDX-License-Identifier: GPL-2.0

set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BASE_DIR="$(dirname "$SCRIPT_DIR")"

IDLE_DURATION=30
OUTPUT_DIR=""
WORKLOAD_CONF="${BASE_DIR}/workloads/workloads.conf"
FILTER_PID=-1
MODULE_PATH="${BASE_DIR}/kmod/mmio_tracer.ko"
MALI_MODULE_PATH=""
CSF_MODE=0
PARALLEL_MODE=0
PARALLEL_GROUP=2
WORKLOAD_FILTER=""
EVALUATION_MODE=0

DEBUGFS="/sys/kernel/debug/mali_mmio"
MODULE_PARAMS="/sys/module/mmio_tracer/parameters"
_STREAM_PID=""

usage() {
    echo "Usage: $0 [-d duration] [-o outdir] [-w workload.conf] [-p pid] [-m module.ko] [-k mali.ko] [-c] [-P] [-E|--evaluation]"
    echo ""
    echo "Modes:"
    echo "  Default       Run each workload sequentially with individual traces."
    echo "  -P            Parallel mode: run workloads in groups under a single"
    echo "                shared trace. Replaces sequential mode (Phase 2)."
    echo "  -E / --evaluation"
    echo "                Evaluation mode: run lavaMD paired with each companion"
    echo "                benchmark (nn, pathfinder, hotspot3D, lud, gaussian) in"
    echo "                5 sequential groups, each with its own MMIO trace."
    echo "                Traces saved to <outdir>/evaluation/. Replaces Phase 2."
    echo ""
    echo "Options:"
    echo "  -k <path>     Path to mali_kbase.ko — enables probe tracing (Phase 0)."
    echo "                Unloads mali_kbase if loaded, then reloads it with"
    echo "                mmio_tracer capturing all probe-time MMIO accesses."
    echo "  -W <names>    Run only the named workloads (comma-separated)."
    echo "                Example: -W hotspot,bfs,gaussian"
    echo "  -c            CSF mode (Mali-G610+). Auto-detected if not specified."
    echo "  -g <size>     Parallel group size (default: 2). Workloads are launched"
    echo "                in groups of this size to avoid GPU OOM."
    exit 1
}

_new_args=""
for _arg in "$@"; do
    case "$_arg" in
        --evaluation)
            _new_args="${_new_args:+$_new_args }-E"
            ;;
        *)
            _q=$(printf '%s' "$_arg" | sed "s/'/'\\\\''/g")
            _new_args="${_new_args:+$_new_args }'${_q}'"
            ;;
    esac
done
eval set -- "${_new_args}"

while getopts "d:o:w:p:m:k:g:W:cEPh" opt; do
    case $opt in
        d) IDLE_DURATION="$OPTARG" ;;
        o) OUTPUT_DIR="$OPTARG" ;;
        w) WORKLOAD_CONF="$OPTARG" ;;
        p) FILTER_PID="$OPTARG" ;;
        m) MODULE_PATH="$OPTARG" ;;
        k) MALI_MODULE_PATH="$OPTARG" ;;
        g) PARALLEL_GROUP="$OPTARG" ;;
        W) WORKLOAD_FILTER="$OPTARG" ;;
        c) CSF_MODE=1 ;;
        E) EVALUATION_MODE=1 ;;
        P) PARALLEL_MODE=1 ;;
        h) usage ;;
        *) usage ;;
    esac
done

if [ -z "$OUTPUT_DIR" ]; then
    TIMESTAMP=$(date +%Y%m%d_%H%M%S)
    OUTPUT_DIR="${BASE_DIR}/results/${TIMESTAMP}"
fi
mkdir -p "$OUTPUT_DIR"


trim() {
    printf '%s' "$1" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//'
}

workload_selected() {
    [ -z "$WORKLOAD_FILTER" ] && return 0
    _check_name="$1"
    _saved_IFS="$IFS"
    IFS=','
    for _wf in $WORKLOAD_FILTER; do
        if [ "$_wf" = "$_check_name" ]; then
            IFS="$_saved_IFS"
            return 0
        fi
    done
    IFS="$_saved_IFS"
    return 1
}

log() {
    _msg="[$(date '+%H:%M:%S')] $*"
    echo "$_msg"
    echo "$_msg" >> "${OUTPUT_DIR}/profiler.log"
}

module_loaded() {
    grep -q "^$1 " /proc/modules 2>/dev/null
}

run_with_timeout() {
    _timeout_sec="$1"
    shift

    "$@" &
    _cmd_pid=$!

    (
        sleep "$_timeout_sec"
        kill -- -"$_cmd_pid" 2>/dev/null || kill "$_cmd_pid" 2>/dev/null
    ) &
    _watchdog_pid=$!

    _ret=0
    wait "$_cmd_pid" 2>/dev/null || _ret=$?

    kill "$_watchdog_pid" 2>/dev/null
    wait "$_watchdog_pid" 2>/dev/null || true

    return $_ret
}


load_module() {
    if module_loaded mmio_tracer; then
        log "Module already loaded, reusing"
    else
        log "Loading mmio_tracer.ko..."
        insmod "$MODULE_PATH" enabled=0
    fi
    echo "$FILTER_PID" > "${MODULE_PARAMS}/filter_pid"
}

unload_module() {
    if module_loaded mmio_tracer; then
        echo 0 > "${MODULE_PARAMS}/enabled"
        rmmod mmio_tracer
        log "mmio_tracer unloaded"
    fi
    if [ -n "$MALI_MODULE_PATH" ] && module_loaded mali_kbase; then
        rmmod mali_kbase 2>/dev/null && log "mali_kbase unloaded" || true
    fi
}


phase_probe() {
    log "=== Phase 0: GPU Driver Probe Tracing ==="

    if [ ! -f "$MALI_MODULE_PATH" ]; then
        log "ERROR: Mali module not found at ${MALI_MODULE_PATH}"
        return 1
    fi

    if module_loaded mali_kbase; then
        log "Unloading mali_kbase for probe tracing..."
        rmmod mali_kbase 2>/dev/null || {
            log "ERROR: Cannot unload mali_kbase (in use?). Skipping Phase 0."
            return 1
        }
        log "mali_kbase unloaded"
    fi

    if module_loaded mmio_tracer; then
        log "Unloading mmio_tracer for clean probe capture..."
        echo 0 > "${MODULE_PARAMS}/enabled" 2>/dev/null || true
        rmmod mmio_tracer
    fi

    log "Loading mmio_tracer.ko (enabled=1, waiting for mali_kbase)..."
    insmod "$MODULE_PATH" enabled=1
    echo "$FILTER_PID" > "${MODULE_PARAMS}/filter_pid"

    log "Loading mali_kbase.ko (probes will activate before probe() runs)..."
    insmod "$MALI_MODULE_PATH"

    sleep 2
    log "Driver probe complete, saving trace..."

    echo 0 > "${MODULE_PARAMS}/enabled"

    cat "${DEBUGFS}/trace" > "${OUTPUT_DIR}/probe.trace"
    _count=$(grep -c '^[0-9]' "${OUTPUT_DIR}/probe.trace" 2>/dev/null || echo 0)
    log "Probe trace saved: ${OUTPUT_DIR}/probe.trace (${_count} events)"

    if [ -r "${DEBUGFS}/job_commits" ]; then
        cat "${DEBUGFS}/job_commits" > "${OUTPUT_DIR}/probe.jobs" 2>/dev/null || true
        _jobs=$(grep -v '^#' "${OUTPUT_DIR}/probe.jobs" 2>/dev/null | awk '{s+=$2} END {print s+0}')
        log "Probe job commits saved: ${OUTPUT_DIR}/probe.jobs (${_jobs} commits)"
    fi

    echo 1 > "${DEBUGFS}/clear"

    log "Phase 0 complete. mmio_tracer and mali_kbase remain loaded."
}


start_trace() {
    echo 1 > "${DEBUGFS}/clear"
    echo 1 > "${MODULE_PARAMS}/enabled"
    log "Tracing started -> $1"
}

stop_trace() {
    echo 0 > "${MODULE_PARAMS}/enabled"

    cat "${DEBUGFS}/trace" > "$1"

    _count=$(grep -c '^[0-9]' "$1" 2>/dev/null || echo 0)
    log "Trace saved: $1 (${_count} events)"

    _jobs_path="${1%.trace}.jobs"
    if [ -r "${DEBUGFS}/job_commits" ]; then
        cat "${DEBUGFS}/job_commits" > "$_jobs_path" 2>/dev/null || true
        _jobs=$(grep -v '^#' "$_jobs_path" 2>/dev/null | awk '{s+=$2} END {print s+0}')
        log "Job commits saved: ${_jobs_path} (${_jobs} commits)"
    fi
}

start_trace_stream() {
    echo 1 > "${DEBUGFS}/clear"
    echo 1 > "${MODULE_PARAMS}/enabled"
    cat "${DEBUGFS}/stream" > "$1" &
    _STREAM_PID=$!
    log "Stream tracing started -> $1 (drain pid: ${_STREAM_PID})"
}

stop_trace_stream() {
    echo 0 > "${MODULE_PARAMS}/enabled"
    sleep 1
    kill "$_STREAM_PID" 2>/dev/null
    wait "$_STREAM_PID" 2>/dev/null || true
    _STREAM_PID=""

    _count=$(grep -c '^[0-9]' "$1" 2>/dev/null || echo 0)
    log "Stream trace saved: $1 (${_count} events)"

    _jobs_path="${1%.trace}.jobs"
    if [ -r "${DEBUGFS}/job_commits" ]; then
        cat "${DEBUGFS}/job_commits" > "$_jobs_path" 2>/dev/null || true
        _jobs=$(grep -v '^#' "$_jobs_path" 2>/dev/null | awk '{s+=$2} END {print s+0}')
        log "Job commits saved: ${_jobs_path} (${_jobs} commits)"
    fi
}


phase_idle() {
    log "=== Phase 1: Idle GPU Baseline (${IDLE_DURATION}s) ==="

    start_trace "${OUTPUT_DIR}/idle.trace"
    sleep "$IDLE_DURATION"
    stop_trace "${OUTPUT_DIR}/idle.trace"
}


phase_workload() {
    log "=== Phase 2: Task-Running GPU ==="

    if [ ! -f "$WORKLOAD_CONF" ]; then
        log "WARNING: No workload config at ${WORKLOAD_CONF}, skipping Phase 2"
        return
    fi

    while IFS='|' read -r name cmd timeout_s; do
        name=$(trim "$name")
        case "$name" in
            ""|\#*) continue ;;
        esac

        workload_selected "$name" || continue

        cmd=$(trim "$cmd")
        timeout_s=$(trim "$timeout_s")
        timeout_s=${timeout_s:-60}

        cmd=$(printf '%s' "$cmd" | sed "s|\${BASE_DIR}|${BASE_DIR}|g;s|\$BASE_DIR|${BASE_DIR}|g")

        log "--- Workload: ${name} (timeout: ${timeout_s}s) ---"
        log "  Command: ${cmd}"

        start_trace "${OUTPUT_DIR}/${name}.trace"

        _exit_code=0
        _saved_dir=$(pwd)
        cd "${BASE_DIR}"
        run_with_timeout "$timeout_s" sh -c "$cmd" \
            > "${OUTPUT_DIR}/${name}.stdout" 2>&1 || _exit_code=$?
        cd "$_saved_dir"

        if [ "$_exit_code" -eq 143 ]; then
            log "  Workload timed out after ${timeout_s}s"
        elif [ "$_exit_code" -ne 0 ]; then
            log "  Workload exited with code ${_exit_code}"
        else
            log "  Workload completed successfully"
        fi

        stop_trace "${OUTPUT_DIR}/${name}.trace"
    done < "$WORKLOAD_CONF"
}


get_workload_field() {
    _gw_name="$1"
    _gw_field="$2"
    while IFS='|' read -r _n _c _t; do
        _n=$(trim "$_n")
        case "$_n" in ""|\#*) continue ;; esac
        if [ "$_n" = "$_gw_name" ]; then
            case "$_gw_field" in
                cmd)     printf '%s' "$(trim "$_c")"; return 0 ;;
                timeout) printf '%s' "$(trim "$_t")"; return 0 ;;
            esac
        fi
    done < "$WORKLOAD_CONF"
    return 1
}

phase_evaluation() {
    log "=== Phase E: Evaluation — lavaMD paired with companions ==="

    if [ ! -f "$WORKLOAD_CONF" ]; then
        log "WARNING: No workload config at ${WORKLOAD_CONF}, skipping evaluation phase"
        return
    fi

    _eval_anchor="lavaMD"
    _eval_companions="nn pathfinder hotspot3D lud gaussian"

    _lava_cmd=$(get_workload_field "$_eval_anchor" cmd) || {
        log "ERROR: '${_eval_anchor}' not found in ${WORKLOAD_CONF}"
        return 1
    }
    _lava_timeout=$(get_workload_field "$_eval_anchor" timeout)
    _lava_timeout=${_lava_timeout:-60}
    _lava_cmd=$(printf '%s' "$_lava_cmd" | \
        sed "s|\${BASE_DIR}|${BASE_DIR}|g;s|\$BASE_DIR|${BASE_DIR}|g")

    mkdir -p "${OUTPUT_DIR}/evaluation"

    _group=0
    _overall=0
    _num_companions=0
    for _c in $_eval_companions; do _num_companions=$((_num_companions + 1)); done

    for _comp in $_eval_companions; do
        _group=$((_group + 1))

        _comp_cmd=$(get_workload_field "$_comp" cmd) || {
            log "WARNING: '${_comp}' not found in ${WORKLOAD_CONF}, skipping group ${_group}/${_num_companions}"
            continue
        }
        _comp_timeout=$(get_workload_field "$_comp" timeout)
        _comp_timeout=${_comp_timeout:-60}
        _comp_cmd=$(printf '%s' "$_comp_cmd" | \
            sed "s|\${BASE_DIR}|${BASE_DIR}|g;s|\$BASE_DIR|${BASE_DIR}|g")

        _trace="${OUTPUT_DIR}/evaluation/group${_group}_${_eval_anchor}_${_comp}.trace"
        log "--- Evaluation Group ${_group}/${_num_companions}: ${_eval_anchor} + ${_comp} ---"

        start_trace "$_trace"

        _lava_script="${OUTPUT_DIR}/evaluation/.run_${_eval_anchor}_g${_group}.sh"
        _comp_script="${OUTPUT_DIR}/evaluation/.run_${_comp}_g${_group}.sh"
        printf '#!/bin/sh\ncd "%s"\n%s\n' "$BASE_DIR" "$_lava_cmd" > "$_lava_script"
        printf '#!/bin/sh\ncd "%s"\n%s\n' "$BASE_DIR" "$_comp_cmd" > "$_comp_script"

        (
            run_with_timeout "$_lava_timeout" setsid sh "$_lava_script" \
                > "${OUTPUT_DIR}/evaluation/${_eval_anchor}_g${_group}.stdout" 2>&1
        ) &
        _lava_pid=$!

        (
            run_with_timeout "$_comp_timeout" setsid sh "$_comp_script" \
                > "${OUTPUT_DIR}/evaluation/${_comp}.stdout" 2>&1
        ) &
        _comp_pid=$!

        log "  [start] ${_eval_anchor} (pid ${_lava_pid})"
        log "  [start] ${_comp} (pid ${_comp_pid})"
        log "  waiting for both to finish..."

        _lava_rc=0
        _comp_rc=0
        wait "$_lava_pid" 2>/dev/null || _lava_rc=$?
        wait "$_comp_pid" 2>/dev/null || _comp_rc=$?

        stop_trace "$_trace"

        if [ "$_lava_rc" -eq 143 ]; then
            log "  ${_eval_anchor} timed out after ${_lava_timeout}s"
        elif [ "$_lava_rc" -ne 0 ]; then
            log "  ${_eval_anchor} exited with code ${_lava_rc}"
        else
            log "  ${_eval_anchor} completed successfully"
        fi

        if [ "$_comp_rc" -eq 143 ]; then
            log "  ${_comp} timed out after ${_comp_timeout}s"
        elif [ "$_comp_rc" -ne 0 ]; then
            log "  ${_comp} exited with code ${_comp_rc}"
        else
            log "  ${_comp} completed successfully"
        fi

        [ "$_lava_rc" -ne 0 ] && _overall=1
        [ "$_comp_rc"  -ne 0 ] && _overall=1

        log "  Group ${_group}/${_num_companions} complete"
    done

    rm -f "${OUTPUT_DIR}/evaluation"/.run_*.sh

    if [ "$_overall" -eq 0 ]; then
        log "All evaluation groups completed successfully"
    else
        log "Some evaluation jobs failed — see stdout files in ${OUTPUT_DIR}/evaluation/"
    fi
}


phase_parallel() {
    log "=== Phase 3: Parallel Workloads (group size: ${PARALLEL_GROUP}) ==="

    if [ ! -f "$WORKLOAD_CONF" ]; then
        log "WARNING: No workload config at ${WORKLOAD_CONF}, skipping Phase 3"
        return
    fi

    _wl_count=0
    _max_timeout=0

    while IFS='|' read -r name cmd timeout_s; do
        name=$(trim "$name")
        case "$name" in
            ""|\#*) continue ;;
        esac

        workload_selected "$name" || continue

        cmd=$(trim "$cmd")
        timeout_s=$(trim "$timeout_s")
        timeout_s=${timeout_s:-60}

        cmd=$(printf '%s' "$cmd" | sed "s|\${BASE_DIR}|${BASE_DIR}|g;s|\$BASE_DIR|${BASE_DIR}|g")

        _wl_count=$((_wl_count + 1))
        echo "$name" >> "${OUTPUT_DIR}/.parallel_names"
        echo "$cmd" >> "${OUTPUT_DIR}/.parallel_cmds"
        echo "$timeout_s" >> "${OUTPUT_DIR}/.parallel_timeouts"

        if [ "$timeout_s" -gt "$_max_timeout" ]; then
            _max_timeout="$timeout_s"
        fi
    done < "$WORKLOAD_CONF"

    if [ "$_wl_count" -eq 0 ]; then
        log "No workloads found, skipping Phase 3"
        return
    fi

    _num_groups=$(( (_wl_count + PARALLEL_GROUP - 1) / PARALLEL_GROUP ))
    log "Running ${_wl_count} workloads in ${_num_groups} groups of ${PARALLEL_GROUP} (max timeout: ${_max_timeout}s)"

    mkdir -p "${OUTPUT_DIR}/parallel"

    start_trace_stream "${OUTPUT_DIR}/parallel/parallel_all.trace"

    _line_no=0
    _group_no=0
    _all_ok=1
    _group_pids=""
    _group_cur=0

    while IFS= read -r _name; do
        _line_no=$((_line_no + 1))
        _cmd=$(sed -n "${_line_no}p" "${OUTPUT_DIR}/.parallel_cmds")
        _timeout=$(sed -n "${_line_no}p" "${OUTPUT_DIR}/.parallel_timeouts")

        if [ "$_group_cur" -eq 0 ]; then
            _group_no=$((_group_no + 1))
            log "--- Group ${_group_no}/${_num_groups} ---"
            _group_pids=""
        fi

        log "  Starting: ${_name} (bg, setsid)"

        _script="${OUTPUT_DIR}/parallel/.run_${_name}.sh"
        printf '#!/bin/sh\n%s\n' "$_cmd" > "$_script"

        (
            run_with_timeout "$_timeout" setsid sh "$_script" \
                > "${OUTPUT_DIR}/parallel/${_name}.stdout" 2>&1
        ) &
        _pid=$!
        _group_pids="${_group_pids} ${_pid}"
        echo "${_pid} ${_name}" >> "${OUTPUT_DIR}/parallel/pid_map.txt"

        _group_cur=$((_group_cur + 1))

        if [ "$_group_cur" -ge "$PARALLEL_GROUP" ]; then
            for _pid in $_group_pids; do
                _ret=0
                wait "$_pid" 2>/dev/null || _ret=$?
                if [ "$_ret" -ne 0 ]; then
                    _all_ok=0
                fi
            done
            log "  Group ${_group_no} done"
            _group_cur=0
        fi
    done < "${OUTPUT_DIR}/.parallel_names"

    if [ "$_group_cur" -gt 0 ]; then
        for _pid in $_group_pids; do
            _ret=0
            wait "$_pid" 2>/dev/null || _ret=$?
            if [ "$_ret" -ne 0 ]; then
                _all_ok=0
            fi
        done
        log "  Group ${_group_no} done"
    fi

    stop_trace_stream "${OUTPUT_DIR}/parallel/parallel_all.trace"

    if [ "$_all_ok" -eq 1 ]; then
        log "  All parallel workloads completed successfully"
    else
        log "  Some parallel workloads exited with errors (see individual stdout files)"
    fi

    {
        echo "# Parallel run: ${_wl_count} workloads in ${_num_groups} groups of ${PARALLEL_GROUP}"
        cat "${OUTPUT_DIR}/.parallel_names"
    } > "${OUTPUT_DIR}/parallel/workloads.txt"

    rm -f "${OUTPUT_DIR}/.parallel_names" "${OUTPUT_DIR}/.parallel_cmds" "${OUTPUT_DIR}/.parallel_timeouts"
    rm -f "${OUTPUT_DIR}/parallel"/.run_*.sh
}



detect_gpu_type() {
    if [ "$CSF_MODE" -eq 0 ]; then
        if [ -d /sys/module/mali_kbase/parameters ] && \
           grep -q 'csf' /sys/module/mali_kbase/parameters/* 2>/dev/null; then
            CSF_MODE=1
            log "Auto-detected CSF GPU"
        elif [ -n "$(find /sys/bus/platform/drivers/mali -maxdepth 2 -name gpu_id -print -quit 2>/dev/null)" ]; then
            _gpu_id=$(cat /sys/bus/platform/drivers/mali/*/gpu_id 2>/dev/null || echo "")
            case "$_gpu_id" in
                0xa8*|0xa9*|0xb0*|0xb2*|0xc0*)
                    CSF_MODE=1
                    log "Auto-detected CSF GPU (GPU_ID: ${_gpu_id})"
                    ;;
            esac
        fi
    fi

    if [ "$CSF_MODE" -eq 1 ]; then
        log "GPU mode: CSF (Mali-G610+)"
    else
        log "GPU mode: JM (Mali-G71)"
    fi
}

collect_metadata() {
    log "Collecting system metadata..."
    _hostname=$(cat /proc/sys/kernel/hostname 2>/dev/null || echo "unknown")
    {
        echo "=== PaDEx MMIO Profile Metadata ==="
        echo "Date: $(date)"
        echo "Hostname: ${_hostname}"
        echo "Kernel: $(uname -r)"
        echo "GPU Mode: $([ "$CSF_MODE" -eq 1 ] && echo "CSF" || echo "JM")"
        echo "Parallel Mode: $([ "$PARALLEL_MODE" -eq 1 ] && echo "yes" || echo "no")"
        echo "Evaluation Mode: $([ "$EVALUATION_MODE" -eq 1 ] && echo "yes" || echo "no")"
        echo "Probe Tracing: $([ -n "$MALI_MODULE_PATH" ] && echo "yes (${MALI_MODULE_PATH})" || echo "no")"
        echo "GPU Driver:"
        cat /sys/module/mali_kbase/parameters/* 2>/dev/null || \
            cat /sys/bus/platform/drivers/mali*/*/gpuinfo 2>/dev/null || \
            echo "  (not available)"
        echo "GPU ID:"
        cat /sys/module/mali_kbase/version 2>/dev/null || \
            cat /sys/bus/platform/drivers/mali*/*/gpu_id 2>/dev/null || \
            echo "  (not available)"
        echo "Tracer stats:"
        cat "${DEBUGFS}/stats" 2>/dev/null || echo "  (module not loaded)"
        echo "Idle Duration: ${IDLE_DURATION}s"
        echo "Filter PID: ${FILTER_PID}"
        echo "Workload Config: ${WORKLOAD_CONF}"
        echo "Workload Filter: $([ -n "$WORKLOAD_FILTER" ] && echo "$WORKLOAD_FILTER" || echo "(all)")"
        echo "Workloads:"
        grep -v '^[[:space:]]*#' "$WORKLOAD_CONF" 2>/dev/null | \
            grep -v '^[[:space:]]*$' | \
            awk -F'|' '{gsub(/^[ \t]+|[ \t]+$/, "", $1); print "  " $1}' \
            || echo "  (none)"
    } > "${OUTPUT_DIR}/metadata.txt"
}


trap '[ -n "$_STREAM_PID" ] && kill "$_STREAM_PID" 2>/dev/null; unload_module; log "Aborted."' INT TERM

log "PaDEx MMIO Profiler starting"
log "Output: ${OUTPUT_DIR}"
if [ -n "$WORKLOAD_FILTER" ]; then
    log "Workload filter: ${WORKLOAD_FILTER}"
fi

if [ ! -d /sys/kernel/debug/tracing ]; then
    log "Mounting debugfs..."
    mount -t debugfs none /sys/kernel/debug
fi

if [ -n "$MALI_MODULE_PATH" ]; then
    phase_probe
fi

load_module
detect_gpu_type
collect_metadata
phase_idle
if [ "$EVALUATION_MODE" -eq 1 ]; then
    phase_evaluation
elif [ "$PARALLEL_MODE" -eq 1 ]; then
    phase_parallel
else
    phase_workload
fi
unload_module

log "Profiling complete. Results in: ${OUTPUT_DIR}"
log "Copy results to the host and run: ./scripts/analyze_results.sh ${OUTPUT_DIR}"
