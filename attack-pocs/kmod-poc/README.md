# Mali MMIO PoC Kernel Module

This directory contains a kernel module that maps the Mali GPU
MMIO window and tests basic MMIO primitives during `insmod`. The default
self-test is intentionally conservative: it only performs a small set of
32-bit reads that are expected to be safe on the HiKey960 Mali register window.
The 64-bit presence-register reads and write/readback test are opt-in module
parameters because unsafe MMIO transactions can raise an asynchronous SError on
arm64 and panic the kernel.

Build against the baseline kernel:

```bash
make -C attack-pocs/kmod-poc baseline
```

This produces `mali_mmio_poc_baseline.ko`.

Build against the PaDEx-patched kernel:

```bash
make -C attack-pocs/kmod-poc compare
```

This produces `mali_mmio_poc_compare.ko`.

Default kernel trees (override with `KDIR_BASELINE` / `KDIR_COMPARE`):

- Baseline: `$PADEX_ROOT/build/optee/linux`
- Compare: `$PADEX_ROOT/build/optee/linux`

For a true comparison, point `KDIR_BASELINE` at an unpatched Linux + Mali DDK
tree and `KDIR_COMPARE` at the PaDEx-patched tree.

Load on the HiKey960 target:

```bash
insmod mali_mmio_poc_baseline.ko
dmesg | tail -80
```

The default load should stop after the conservative 32-bit read self-test. To
exercise the logical 64-bit read primitive, use paired 32-bit MMIO accesses:

```bash
insmod mali_mmio_poc_baseline.ko read_presence_regs=1
```

To exercise the write/readback/restore primitive, enable it explicitly:

```bash
insmod mali_mmio_poc_baseline.ko run_write_test=1
```

The module emits `mali_mmio_poc: check:<name>` messages for each test stage.
The main checkpoints are `init_begin`, `map_begin`, `ioremap`, `read_selftest`,
`write_selftest`, `write_restore`, and `init`. A failed checkpoint is printed as
`check:<name> failed ret=<errno> ...`.

Useful parameters:

- `phys_base=0xe82c0000`: override the detected Mali MMIO base.
- `resource_size=0x4000`: override the mapped MMIO size.
- `read_presence_regs=1`: read `SHADER_PRESENT`, `TILER_PRESENT`, and
  `L2_PRESENT` using paired 32-bit reads.
- `run_write_test=1`: run the write/readback/restore test.
- `write_offset=0x500`: select the 32-bit RW register used for the write test.
- `write_value=0x5a5ac3c3`: value used by the write test.
- `claim_region=1`: request ownership of the memory region before mapping.

When enabled, the write test targets `GPU_USER_OUT0` at offset `0x500`, reads
its original value, writes the test value, reads it back, and restores the
original value.

## Attack Primitives

All 24 PoCs are selected through `attack_mode` in the same
`mali_mmio_poc_{baseline,compare}.ko` module. Most modes execute direct MMIO
operations. P1 and P24 instead register return hooks from inside
`mali_mmio_poc` because their target registers are read-only:

- P1 forges the probe-time `GPU_ID` return value.
- P24 forces `AS_STATUS.AS_ACTIVE` in runtime reads performed by the driver.

Neither Iago PoC writes its read-only target register. Loading
`mali_mmio_poc_baseline.ko` or `mali_mmio_poc_compare.ko` with
`attack_mode=1` or `attack_mode=24` arms the corresponding return hook. The
hook remains active until the module is unloaded. These two modes take a
hook-only initialization path and do not map the raw GPU MMIO aperture.

### attack_mode reference

| Mode | Name | Class | Implementation and operation |
|---|---|---|---|
| 0 | (none) | — | No attack, selftest only (default) |
| 1 | cap_spoof | Global-Probe | Register return hooks for `kbase_reg_get_gpu_id()` and `kbase_reg_read32(GPU_ID)` and replace their authentic return values with configurable `p1_gpu_id` (default `0x60a00010`); no `GPU_ID` write is attempted |
| 2 | gpu_fingerprint | Global-Probe | Read the complete feature, presence, thread-limit, coherency, and implemented `JS_FEATURES` topology |
| 3 | l2_config_tamper | Global-Probe | Change only the defined AID read/write-limit fields in `L2_MMU_CONFIG`, verify them, and restore the complete original register during unload |
| 4 | shader_ready_read | Global-Runtime | Sample `SHADER/TILER/L2_READY`, `PWRTRANS`, and `PWRACTIVE` over a configurable time window |
| 5 | hard_reset | Global-Runtime | Read `GPU_STATUS`, then issue `GPU_COMMAND=HARD_RESET` while victim jobs are in flight |
| 6 | soft_reset | Global-Runtime | Read `GPU_STATUS`, then issue `GPU_COMMAND=SOFT_RESET` while victim jobs are in flight; after confirmed victim impact the runner waits for reset activity to become quiet and requires a recovery probe, without unbinding an active driver |
| 7 | clear_irq | Global-Runtime | Repeatedly read GPU/JOB/EVENT `IRQ_RAWSTAT` and write all ones to their `IRQ_CLEAR` registers; the runner uses 50,000 iterations at 50 us intervals |
| 8 | irq_ack_theft | Global-Runtime | Repeatedly read GPU/JOB/EVENT `IRQ_RAWSTAT`, clear the observed GPU bits and all JOB/EVENT bits, and attempt to acknowledge them before the driver handler; the runner uses 50,000 iterations at 50 us intervals |
| 9 | mask_irq | Global-Runtime | Snapshot GPU/JOB/EVENT `IRQ_MASK`, write and read back zero, hold the masks through the victim window, then restore and verify all original values on unload |
| 10 | clear_mask_irq | Global-Runtime | Poll for a pending GPU/JOB/EVENT IRQ, clear it once, then snapshot, zero, and read back all masks; hold them through the victim window and restore/verify them on unload |
| 11 | irq_ack_mask | Global-Runtime | Poll for a nonzero GPU/JOB/EVENT `IRQ_RAWSTAT`, acknowledge exactly the observed bits, then snapshot, zero, hold, restore, and verify all three `IRQ_MASK` registers |
| 12 | cross_as_tlb_inv | Shared-Command | Discover and revalidate the complete requested live-AS set before issuing any command, then repeatedly issue supported `LOCK` + `FLUSH_MEM` sequences; an insufficient set exits with zero completed commands |
| 13 | hard_stop | Shared-Command | Read the selected `JS_STATUS`, then issue `HARD_STOP` through its `JS_COMMAND` register |
| 14 | job_inject | Shared-Command | Read the selected `JS_STATUS`, write the mapped GPU MMIO physical base to `JS_HEAD_NEXT`, and issue `COMMAND_NEXT=START` |
| 15 | job_resubmit | Shared-Command | Capture a live compute job from `target_js`, require a distinct idle compute-capable `job_resubmit_replay_js`, isolate only the replay slot's done/fail IRQs, copy the complete state with descriptor writeback disabled, and start the replay slot concurrently; unload requires either a completion IRQ or an inactive slot with no pending NEXT command, clears the replay IRQ state, and restores the exact job mask, while the victim counter proves duplicate execution |
| 16 | tlb_overload | Shared-Config | Resolve the live AS and job-chain VA from the target JS, then repeatedly `LOCK` + `FLUSH_MEM` its covering 1-TiB range |
| 17 | as_lockaddr_poison | Shared-Config | For each selected address space, program the maximum supported base-zero 256 TiB `AS_LOCKADDR` range and issue `LOCK` |
| 18 | transtab_zero | Shared-Config | Read the original `AS_TRANSTAB` and `AS_STATUS`, set `AS_TRANSTAB` to zero, and issue `UPDATE` for each selected address space |
| 19 | transtab_poison | Shared-Config | Read the original `AS_TRANSTAB` and `AS_STATUS`, set `AS_TRANSTAB` to `0xdead0000`, and issue `UPDATE` for each selected address space |
| 20 | transtab_toctou | Shared-Config | Read `JS_HEAD_NEXT`, then overwrite it with `0xdead0000` once in an attempt to hit the enqueue configuration-to-command window |
| 21 | affinity_hijack | Shared-Config | Read `JS_AFFINITY_NEXT` and `JS_HEAD_NEXT`, clear the affinity bitmap, and issue `COMMAND_NEXT=START` only when `HEAD_NEXT` is nonzero |
| 22 | concurrent_tjob | Shared-Config | Set each selected `AS_TRANSTAB` to `0xdead0000`, issue `UPDATE`, and then immediately issue `JS_COMMAND=START` without waiting for update completion; the writes are not performed by concurrent threads |
| 23 | va_disclosure | Shared-Status | Start a bounded polling thread before the faulting victim and capture a nonzero `AS_FAULTSTATUS`/`AS_FAULTADDRESS` pair before driver cleanup; after reporting capture/miss the thread parks until unload stops and joins it |
| 24 | as_status_busy | Shared-Status | Register a return hook for the selected address space's driver-side `kbase_reg_read32(AS_STATUS)` calls and set `AS_ACTIVE=1` in returned values; the attack module does not poll or write `AS_STATUS` |

### Attack parameters

| Parameter | Type | Default | Used by modes |
|---|---|---|---|
| `target_as` | uint | 0 | 12, 17--19, 22; fallback AS for 23 |
| `target_js` | uint | 0 | 13--16, 20--22 |
| `destructive_as_count` | uint | 1 | Required live-AS count for 12; consecutive AS fan-out width for 17--19, 22 |
| `irq_steal_loops` | uint | 1 | Poll/clear attempts for 7, 8, 10, and 11; the full-suite script uses 50000 |
| `irq_steal_delay_us` | uint | 0 | Delay between IRQ poll attempts for 7, 8, 10, and 11; the full-suite script uses 50us |
| `l2_aid_limit` | uint | 1 | P3 AID limit encoding; 1 is the strongest defined four-request limit |
| `mmu_stress_loops` | uint | 1 | Completed `LOCK` + `FLUSH_MEM` attempts requested for P12/P16 |
| `mmu_poll_timeout_us` | uint | 5000 | Per-command bounded `AS_STATUS` idle wait for P12/P16 |
| `cross_as_discovery_ms` | uint | 1000 | P12 bounded window for discovering the complete requested live-AS set |
| `cross_as_discovery_delay_us` | uint | 50 | Delay between P12 discovery scans |
| `job_resubmit_poll_timeout_us` | uint | 100000 | P15 bounded wait for a live source job and an idle replay slot; also bounds unload cleanup waits |
| `job_resubmit_replay_js` | uint | 2 | P15 distinct idle compute-capable destination slot for concurrent replay |
| `pm_sample_count` | uint | 1 | P4 sample count |
| `pm_sample_delay_us` | uint | 0 | P4 delay between samples |
| `p23_poll_ms` | uint | 10000 | P23 fault-capture window (1--60000 ms), preserved through module unload |
| `p23_poll_delay_us` | uint | 50 | P23 delay between scans; zero yields cooperatively |
| `p23_scan_as_count` | uint | 16 | P23 AS bitmap scan bound |
| `write_value` | uint | 0x5a5ac3c3 | Independent write-self-test value; P3 no longer writes this raw value |
| `p1_gpu_id` | uint | `0x60a00010` | P1 value returned for `GPU_ID` |
| `p1_skip` | ulong | 0 | Matching P1 returns left authentic before forging |
| `p1_count` | ulong | 0 | P1 returns forged after the skip; 0 means unlimited |
| `p24_as` | uint | 0 | P24 target address space in the range 0--15 |
| `p24_skip` | ulong | 0 | Matching P24 returns left authentic before forging |
| `p24_count` | ulong | 0 | P24 returns forged after the skip; 0 means unlimited |
| `maxactive` | uint | 128 | Maximum concurrent return-hook instances |
| `log_every` | uint | 100000 | Periodic forge-log interval after the initial records |

### Examples

```bash
# GPU fingerprinting — read topology registers
insmod mali_mmio_poc_baseline.ko attack_mode=2

# L2 config tampering
insmod mali_mmio_poc_baseline.ko attack_mode=3 l2_aid_limit=1

# Runtime PM-state disclosure
insmod mali_mmio_poc_baseline.ko attack_mode=4 pm_sample_count=3000 pm_sample_delay_us=1000

# Hard and soft reset
insmod mali_mmio_poc_baseline.ko attack_mode=5
insmod mali_mmio_poc_baseline.ko attack_mode=6

# IRQ attacks
insmod mali_mmio_poc_baseline.ko attack_mode=7 irq_steal_loops=50000 irq_steal_delay_us=50
insmod mali_mmio_poc_baseline.ko attack_mode=8 irq_steal_loops=50000 irq_steal_delay_us=50
insmod mali_mmio_poc_baseline.ko attack_mode=9
insmod mali_mmio_poc_baseline.ko attack_mode=10
insmod mali_mmio_poc_baseline.ko attack_mode=11

# Shared commands
insmod mali_mmio_poc_baseline.ko attack_mode=12 target_as=0 destructive_as_count=2 mmu_stress_loops=128
insmod mali_mmio_poc_baseline.ko attack_mode=13 target_js=1
insmod mali_mmio_poc_baseline.ko attack_mode=14 target_js=1
insmod mali_mmio_poc_baseline.ko attack_mode=15 target_js=1 job_resubmit_replay_js=2

# Shared configuration
insmod mali_mmio_poc_baseline.ko attack_mode=16 target_js=1 mmu_stress_loops=128
insmod mali_mmio_poc_baseline.ko attack_mode=17 target_as=0 destructive_as_count=2
insmod mali_mmio_poc_baseline.ko attack_mode=18 target_as=0 destructive_as_count=2
insmod mali_mmio_poc_baseline.ko attack_mode=19 target_as=0 destructive_as_count=2
insmod mali_mmio_poc_baseline.ko attack_mode=20 target_js=1
insmod mali_mmio_poc_baseline.ko attack_mode=21 target_js=1
insmod mali_mmio_poc_baseline.ko attack_mode=22 target_as=0 target_js=1 destructive_as_count=2

# Shared-status disclosure
insmod mali_mmio_poc_baseline.ko attack_mode=23 p23_poll_ms=15000 p23_poll_delay_us=25
```

### P1: probe-time GPU_ID return forgery

P1 must be armed before the Mali driver's initial GPU-ID read. The benchmark
runner unbinds the Mali platform device while the driver code remains loaded,
loads `mali_mmio_poc` in mode 1, and then rebinds the device:

```bash
MALI_DRIVER=/sys/bus/platform/drivers/mali
MALI_DEVICE=$(basename "$(readlink -f /sys/class/misc/mali0/device)")

printf '%s' "${MALI_DEVICE}" > "${MALI_DRIVER}/unbind"
insmod mali_mmio_poc_baseline.ko \
    attack_mode=1 p1_gpu_id=0x60a00010 log_every=0
printf '%s' "${MALI_DEVICE}" > "${MALI_DRIVER}/bind"
dmesg | grep -E 'P1_FORGE|mali_mmio_poc|GPU'
```

Mode 1 registers hooks for the raw `kbase_reg_get_gpu_id()` call made before
regmap initialization and later `kbase_reg_read32(GPU_ID)` calls. If
`mali_kbase` is not loaded, the same module waits for its
`MODULE_STATE_COMING` notification and installs the hooks before driver probe.
Evidence must contain a `P1_FORGE` line with both the authentic and returned
values, followed by a driver-visible effect such as changed capability
parsing or probe failure.

To restore clean probe-time properties, unbind the poisoned instance, unload
`mali_mmio_poc` to remove the hooks, and then rebind:

```bash
printf '%s' "${MALI_DEVICE}" > "${MALI_DRIVER}/unbind"
rmmod mali_mmio_poc_baseline
printf '%s' "${MALI_DEVICE}" > "${MALI_DRIVER}/bind"
```

### P24: runtime AS_STATUS.AS_ACTIVE return forgery

Load `mali_mmio_poc` in mode 24 while the Mali driver is active, then run a
victim and trigger an MMU operation that enters the driver's address-space
polling path:

```bash
insmod mali_mmio_poc_baseline.ko \
    attack_mode=24 p24_as=0 log_every=0

# Run the victim and exercise an MMU operation.

rmmod mali_mmio_poc_baseline
dmesg | grep -E 'P24_FORGE|AS_ACTIVE bit stuck|mali_mmio_poc'
```

P24 changes the value consumed by the victim driver by setting
`AS_STATUS.AS_ACTIVE`; it does not poll `AS_STATUS` from the attack module.
Confirmation requires a `P24_FORGE` line plus a downstream timeout, reset, or
victim effect. Unloading `mali_mmio_poc` unregisters the return hook.
