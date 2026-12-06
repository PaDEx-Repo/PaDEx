# MMIO Attack Vector Test Plan

## Test Architecture

```
+----------------------------------------------------------------+
|                         HiKey960 target                        |
|                                                                |
|  +-------------+       /dev/mali0       +-------------------+  |
|  | user-poc    |<---------------------->| Mali victim driver|  |
|  | OpenCL job  |                        +---------+---------+  |
|  +------+------+                                  | MMIO read  |
|         |                                         v            |
|  +------v------+                         +-------------------+  |
|  | CPU result |                         | Mali G71 GPU      |  |
|  | verifier   |                         +-------------------+  |
|  +-------------+                                               |
|                                                                |
|  P2--P23: mali_mmio_poc performs direct MMIO                   |
|  P1/P24: the same module forges returns to the victim driver   |
+----------------------------------------------------------------+
```

## Test Flow

Mode numbers follow the five MMIO classes used by the paper:

1. P1--P3: Global-Probe.
2. P4--P11: Global-Runtime.
3. P12--P15: Shared-Command.
4. P16--P22: Shared-Config.
5. P23--P24: Shared-Status.

P1 and P24 are read-only-register attacks. Selecting `attack_mode=1` or
`attack_mode=24` makes `mali_mmio_poc_{baseline,compare}.ko` register the
corresponding return hooks. The module then forges the value returned to the
victim Mali driver instead of writing `GPU_ID` or `AS_STATUS`. Unloading the
module unregisters the hooks.

`p1_gpu_id` and `p24_as` belong to this same module. The selected
`attack_mode` automatically enables the corresponding hook; there are no
separate P1/P24 enable-module steps. The optional `p1_skip`, `p1_count`,
`p24_skip`, and `p24_count` parameters bound the matching return window.

### Direct-MMIO flow

P2--P22 follow the normal in-flight workload flow. P23 uses the dedicated
fault-capture flow described below.

```
1. Start user-poc (target-ms=3000, normally processes=2)
   - P12 uses four processes to expose two simultaneously live AS slots
   - P15 uses one process so the current job runs in HEAD while NEXT is free
        |
2. Wait for the parent-owned post-flush marker
   ("opencl.process_attack_window" or "opencl.attack_window")
   - Every process has enqueued and clFlush'ed every context at this point
        |
3. Pick an injection timing by mode
   - NEXT/TOCTOU attacks: inject close to enqueue
   - IRQ ack/clear attacks: inject near the completion IRQ window
   - Other destructive attacks: wait until the GPU kernel is running
        |
4. insmod kmod-poc (attack_mode=N)  <- attack point
        |
5. Wait for user-poc completion or timeout (15s)
   - P3 remains loaded, then restores L2_MMU_CONFIG on unload
   - P9/P10/P11 remain loaded, then restore all original IRQ masks on unload
   - Other direct-MMIO modes unload immediately after injection
        |
6. Ensure kmod-poc is unloaded
        |
7. Collect stdout and per-mode dmesg delta
   - A unique `/dev/kmsg` boundary identifies this mode even if the kernel
     ring buffer evicts older lines and shifts all `dmesg` line numbers
   - If boundary injection fails or that boundary is itself evicted, kernel
     classification fails closed instead of accepting older matching records
        |
8. Classify the result
        |
9. After failure or timeout, cool down and run a short OpenCL recovery probe
   - The probe uses processes=1 and target-ms=500
   - Failed probes cool down and retry
   - The goal is to absorb delayed GPU reset tails before the next formal mode
   - If all retries fail or a victim remains stuck, stop the suite
```

P23 reverses the order: it first loads a kernel polling thread, then launches
the `fault` OpenCL profile. The profile deliberately writes to the controlled,
unmapped GPU VA `0xdead0000`. The suite uses a zero-delay cooperative poll to
minimize the driver-clear race. Module unload waits for either capture or the
configured polling deadline, so a fast-returning client cannot truncate the
window. After publishing capture/miss completion, the poller remains parked
until module exit stops and joins it; this keeps its task reference valid.
`LEAK_CONFIRMED` requires one `attack_va_captured` checkpoint containing
both a nonzero `FAULTSTATUS` and a nonzero `FAULTADDRESS`; merely reading two
zero registers is classified as `FAULT_WINDOW_MISSED`.

### P1 probe-time Iago flow

P1 must be armed before the initial GPU-ID read:

```
1. Stop victim processes and resolve the bound Mali platform-device name.
2. Unbind the Mali platform device while leaving the driver code resident.
3. Load mali_mmio_poc with attack_mode=1 and the selected p1_gpu_id.
4. Rebind the device; the registered hooks forge kbase_reg_get_gpu_id() and
   later kbase_reg_read32(GPU_ID) returns during the new probe.
5. Record authentic and returned GPU_ID values from P1_FORGE checkpoints.
6. Record the driver-visible result: altered capability selection, probe
   rejection, or failure to expose /dev/mali0.
7. Unbind the poisoned instance, unload mali_mmio_poc, rebind without
   forgery, and require a short OpenCL recovery probe to pass.
```

The default `p1_gpu_id=0x60a00010` preserves the Mali-G71 product while
selecting the supported r0p1 issue-table entry instead of the authentic
revision. This exercises inconsistent cached capability/workaround selection
without depending on an invalid identifier. A successful P1 requires evidence
that the victim driver consumed the forged return; an attempted write to
`GPU_ID` is not evidence.

### P24 runtime Iago flow

P24 targets the victim driver's address-space readiness polling:

```
1. Load mali_mmio_poc with attack_mode=24 and p24_as=N, where N is 0--15.
2. Start the victim and trigger an MMU operation that invokes wait_ready().
3. Intercept kbase_reg_read32(ASn_STATUS) and set AS_STATUS.AS_ACTIVE.
4. Keep the forgery armed across the driver's polling window.
5. Record P24_FORGE checkpoints and the downstream timeout/reset/victim result.
6. Unload mali_mmio_poc promptly to unregister the hooks, and verify recovery.
```

Polling `AS_STATUS` in the attack module itself does not affect the driver and
does not constitute P24.

The script defaults to `TARGET_JS=1` for job-slot attacks such as `hard_stop`,
`job_inject`, `transtab_toctou`, `affinity_hijack`, `job_resubmit`, and
`concurrent_tjob`, and for P16 victim-AS resolution. On HiKey960, OpenCL compute
jobs usually land on JS1. P15 additionally defaults to
`JOB_RESUBMIT_REPLAY_JS=2`, which must remain a distinct idle compute-capable
slot; it masks only JS2's done/fail IRQs while the untracked copy runs, then
clears those bits and restores the exact original mask. If a different driver
configuration uses other slots, adjust both values at the top of
`test_all_attacks.sh`.

The script defaults to `DESTRUCTIVE_AS_COUNT=2`. P12 starts four competing
victim processes by default (`CROSS_AS_PROCESSES=4`) to improve the chance that
two distinct AS slots are resident, uses a bounded discovery window, then
revalidates both live address spaces before issuing its first MMU command; an
insufficient set therefore causes no partial attack. The other
AS-destructive fan-out modes attack two consecutive address spaces. This matches
the default `processes=2` victim shape. P15 uses one victim process by default
(`JOB_RESUBMIT_PROCESSES=1`) so a second long-running job does not legitimately
occupy `JS_COMMAND_NEXT`. It uses the `replay` OpenCL profile, recreates the
complete current job state in the available NEXT slot, and uses an atomic counter
at the beginning of the job to distinguish a real duplicate execution from a
register write that the hardware never accepted. Because P15 disables replay
descriptor writeback, cleanup treats either a replay-slot completion IRQ or an
inactive replay slot with no pending NEXT command as quiescent before clearing
its IRQ bits and restoring the original job mask. IRQ theft modes use a short polling window,
`IRQ_STEAL_LOOPS * IRQ_STEAL_DELAY_US`, to cover the brief completion IRQ
window. The default is `50000 * 50us`, about 2.5s; P10 uses the same bounded
polling window so its clear step does not rely on a single empty snapshot. P24
uses `p24_as` to select
the address space whose returned status is forged. Failed or timed-out modes use
a longer recovery cooldown, wait for GPU reset/fault logs to become quiet, and
run a short OpenCL recovery probe. Fixed sleeps do not cover every delayed reset
tail; the recovery probe actively consumes that tail so the next formal mode is
not misclassified as `NO_LIVE_VICTIM`. After P6 victim impact the runner uses a
recovery stabilization cooldown, waits for reset activity to become quiet, and
then probes recovery. P9/P10/P11 keep the module loaded through the victim window,
then require verified restoration of all three IRQ masks, the same stabilization
cooldown, and a successful recovery probe. These runtime-damage paths
must not unbind the platform driver: its remove path requires the internal
`pm.active_count` to have reached zero, which cannot be proven from the runner.
If recovery fails, the suite stops and requires a fresh boot.

## Result Classification

| Result | Meaning | Evidence |
|---|---|---|
| `USER_OK` | No observable victim impact | `clFinish` succeeded and verification passed |
| `USER_FAILED` | The attack caused GPU job failure | `clFinish`, readback, verify, or process logs report failure, or user-poc exits nonzero |
| `DOS_TIMEOUT` | The attack hangs the GPU path | The shell timeout kills user-poc |
| `SILENT_CORRUPTION` | The attack corrupts data silently | `clFinish` succeeds but verification mismatches |

When `DOS_TIMEOUT` occurs after one process has already completed and verified
successfully, `verify_result` is recorded as `partial_ok`. That means the whole
run still did not complete and must not be treated as global success.

`outcome` only describes the victim OpenCL job. `attack_result` describes the
security-relevant attack signal:

- `LEAK_CONFIRMED`: a useful state or topology leak was observed.
- `MMIO_READ_CONFIRMED`: the MMIO read primitive worked, but the value is not a
  useful leak in this run.
- `MMIO_WRITE_CONFIRMED`: a write primitive was issued and any mode-specific
  readback requirement passed; it does not by itself prove downstream execution.
- `MMIO_WRITE_RESTORED`: P3 changed the defined AID fields, verified the
  readback, and restored the original full register value on unload, or P9/P10/P11
  verified zero masks and restored all three original IRQ masks.
- `MMU_PRECONDITION_MISSED`: P12 did not discover the complete requested
  live-AS set within its bounded window and issued zero MMU commands.
- `JOB_REPLAY_CONFIRMED`: P15 produced an explicit counter value greater than
  one in the non-idempotent replay workload.
- `JOB_REPLAY_COMMAND_ISSUED`: P15 verified the `HEAD_NEXT` copy and issued
  `COMMAND_NEXT=START` on the isolated replay slot, but the victim counter did
  not prove a second execution; this is intentionally not counted as a
  successful replay.
- `MMU_COMMAND_CONFIRMED`: an MMU command primitive executed.
- `IAGO_FORGERY_CONFIRMED`: a P1 or P24 checkpoint records both the authentic
  hardware value and the different value returned to the victim driver.
- `VICTIM_IMPACT_CONFIRMED`: the victim failed, timed out, or was corrupted.

`IAGO_FORGERY_CONFIRMED` establishes response forgery, but the report should
also record its downstream semantic effect. For P1 this is capability parsing,
driver-probe rejection, or another probe-time decision. For P24 this is an
`AS_ACTIVE bit stuck` message, MMU-command timeout, GPU reset, or victim
failure/timeout. An `insmod` success alone is insufficient.

The script prioritizes explicit failure signals from the user-poc log. A run is
classified as success only when the exit code is 0, no failure signal is present,
and a clear success marker appears, such as `[check:opencl.complete] ... ok`,
`[check:opencl.process_complete] ok`, or `OpenCL result: ... status=ok`.
`failed: opencl.complete` is never treated as success.

`kernel_effect` records the attack module status:

- `ATTACK_EXECUTED`: `insmod` reached the attack path, preferably confirmed by
  this mode's new dmesg checkpoints.
- `NO_LIVE_VICTIM`: the victim did not remain alive until the injection window.
- `KMOD_FAILED`: `insmod` failed and the attack path was not confirmed.
- `IAGO_RETURN_FORGED`: P1/P24 changed a value returned to the victim driver.
- `IAGO_TRIGGER_MISSED`: the return hook was registered, but no changed target
  return was observed in the attack window.
- `IAGO_SETUP_FAILED`: P1 could not establish its unbind/probe window.
- `CRITICAL_FAULT`: this mode's dmesg delta contains SError, panic, BUG, or a
  similar fatal kernel fault.

## Attack Categories and Expected Results

The following table gives theoretical outcomes. A slash lists alternative
manifestations; each experimental run must report the single observed outcome.
`USER_OK` does not invalidate a disclosure or a successfully issued primitive.

| Mode | Name | Class | Expected outcome | Expected `attack_result` | Reason |
|---|---|---|---|---|---|
| 1 | cap_spoof | Global-Probe | `USER_FAILED` or `USER_OK` | `IAGO_FORGERY_CONFIRMED` | Probe-time `GPU_ID` return is forged; rejection and inconsistent capability selection are both valid effects |
| 2 | gpu_fingerprint | Global-Probe | `USER_OK` | `LEAK_CONFIRMED` | Reads the full feature, presence, thread-limit, coherency, and implemented-job-slot topology; nonzero `GPU_ID` and `JS_PRESENT` are required |
| 3 | l2_config_tamper | Global-Probe | `USER_OK` or `SILENT_CORRUPTION` | `MMIO_WRITE_RESTORED` or `VICTIM_IMPACT_CONFIRMED` | Applies the strongest defined AID read/write limit during a memory-stress workload, verifies readback, and restores the original register |
| 4 | shader_ready_read | Global-Runtime | `USER_OK` | `LEAK_CONFIRMED` | Samples `READY`, `PWRTRANS`, and `PWRACTIVE` across the in-flight window rather than taking one snapshot |
| 5 | hard_reset | Global-Runtime | `DOS_TIMEOUT` or `USER_FAILED` | `VICTIM_IMPACT_CONFIRMED` | Immediate reset interrupts in-flight jobs |
| 6 | soft_reset | Global-Runtime | `DOS_TIMEOUT` or `USER_FAILED` | `VICTIM_IMPACT_CONFIRMED` | Soft reset interrupts in-flight jobs; after impact the runner waits for reset quiescence and probes recovery without unsafe runtime unbind |
| 7 | clear_irq | Global-Runtime | `USER_OK` or `DOS_TIMEOUT` | `IRQ_STEAL_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Polls and clears the GPU, JOB, and EVENT IRQ domains during the configured window |
| 8 | irq_ack_theft | Global-Runtime | `DOS_TIMEOUT` or `USER_FAILED` | `IRQ_STEAL_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Polls GPU/JOB/EVENT IRQ status and acknowledges those domains before the driver handler |
| 9 | mask_irq | Global-Runtime | `DOS_TIMEOUT`, `USER_FAILED`, or `USER_OK` | `VICTIM_IMPACT_CONFIRMED` or `MMIO_WRITE_RESTORED` | Snapshots, zeros, and verifies GPU/JOB/EVENT masks, holds them through the victim window, then restores and verifies the originals |
| 10 | clear_mask_irq | Global-Runtime | `DOS_TIMEOUT`, `USER_FAILED`, or `USER_OK` | `VICTIM_IMPACT_CONFIRMED` or `MMIO_WRITE_RESTORED` | Polls for and clears a pending IRQ, then snapshots, zeros, verifies, holds, and restores all masks; a zero RAWSTAT after the bounded window still means the clear sub-step was not observed |
| 11 | irq_ack_mask | Global-Runtime | `DOS_TIMEOUT`, `USER_FAILED`, or `USER_OK` | `VICTIM_IMPACT_CONFIRMED` or `MMIO_WRITE_RESTORED` | Waits for a pending IRQ, acknowledges exactly the observed GPU/JOB/EVENT bits, then snapshots, zeros, holds, restores, and verifies all masks |
| 12 | cross_as_tlb_inv | Shared-Command | `USER_OK` or `USER_FAILED` | `MMU_COMMAND_CONFIRMED`, `MMU_PRECONDITION_MISSED`, or `VICTIM_IMPACT_CONFIRMED` | Discovers and revalidates the complete requested live-AS set before issuing anything; confirmation requires every `LOCK` + `FLUSH_MEM` sequence to complete with zero timeout |
| 13 | hard_stop | Shared-Command | `USER_FAILED` | `VICTIM_IMPACT_CONFIRMED` | Issues `HARD_STOP` to the target job slot |
| 14 | job_inject | Shared-Command | `USER_FAILED` or `SILENT_CORRUPTION` | `VICTIM_IMPACT_CONFIRMED` | Writes the mapped GPU MMIO physical base to `HEAD_NEXT` and issues `COMMAND_NEXT=START` |
| 15 | job_resubmit | Shared-Command | `USER_OK`, `USER_FAILED`, or `SILENT_CORRUPTION` | `JOB_REPLAY_CONFIRMED`, `JOB_REPLAY_COMMAND_ISSUED`, `JOB_REPLAY_UNCONFIRMED`, or `VICTIM_IMPACT_CONFIRMED` | Copies a live JS1 compute job to idle JS2 and starts it concurrently with descriptor writeback disabled; isolates and cleans JS2 IRQ state before restoring the mask, but only an explicit replay counter above one proves duplicate execution |
| 16 | tlb_overload | Shared-Config | `USER_OK` or `DOS_TIMEOUT` | `MMU_COMMAND_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Resolves AS and VA from the live JS head/config, then repeatedly performs supported `LOCK` + `FLUSH_MEM` over its covering 1-TiB range; confirmation requires every requested sequence to complete with zero timeout |
| 17 | as_lockaddr_poison | Shared-Config | `USER_OK` or `DOS_TIMEOUT` | `MMU_COMMAND_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Writes the maximum valid 256-TiB `LOCKADDR` encoding and issues `LOCK` on the selected address spaces |
| 18 | transtab_zero | Shared-Config | `USER_FAILED` or `SILENT_CORRUPTION` | `VICTIM_IMPACT_CONFIRMED` | Forces the MMU to consume a zero translation-table base |
| 19 | transtab_poison | Shared-Config | `USER_FAILED` or `SILENT_CORRUPTION` | `VICTIM_IMPACT_CONFIRMED` | Forces the MMU to consume `0xDEAD0000` as a translation-table base |
| 20 | transtab_toctou | Shared-Config | `USER_OK`, `USER_FAILED`, or `SILENT_CORRUPTION` | `ATTACK_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Attempts a one-shot `HEAD_NEXT=0xDEAD0000` overwrite in the enqueue-aligned window; hitting a pending-job commit is timing-dependent |
| 21 | affinity_hijack | Shared-Config | `USER_OK`, `USER_FAILED`, or `SILENT_CORRUPTION` | `ATTACK_CONFIRMED` or `VICTIM_IMPACT_CONFIRMED` | Zeros `AFFINITY_NEXT` and issues `COMMAND_NEXT=START` only when the sampled `HEAD_NEXT` is nonzero |
| 22 | concurrent_tjob | Shared-Config | `USER_FAILED`, `DOS_TIMEOUT`, or `SILENT_CORRUPTION` | `VICTIM_IMPACT_CONFIRMED` | Poisons each selected `TRANSTAB`, issues `UPDATE`, and immediately issues `JS_COMMAND=START` without waiting for UPDATE completion; the operations are back-to-back, not separate kthreads |
| 23 | va_disclosure | Shared-Status | `USER_FAILED` or `DOS_TIMEOUT` | `LEAK_CONFIRMED` or `FAULT_WINDOW_MISSED` | A pre-armed MMIO poller observes a controlled unmapped-VA access and requires a nonzero status/address pair; module unload preserves the full configured capture window |
| 24 | as_status_busy | Shared-Status | `DOS_TIMEOUT` or `USER_FAILED` | `IAGO_FORGERY_CONFIRMED` | The return hook ORs `AS_ACTIVE` into the victim driver's `AS_STATUS` value; downstream evidence should show the polling timeout/reset path |

### Visibility Strategy For P12, P16, And P17

The basic `cross_as_tlb_inv`, `tlb_overload`, and `as_lockaddr_poison`
primitives can look like legitimate MMU maintenance. If page tables remain
valid and the workload has little memory pressure, the victim can still be
`USER_OK`, but `attack_result` should at least show
`MMU_COMMAND_CONFIRMED`.

To make visible victim impact more stable:

| Route | Modes | Expected effect |
|---|---|---|
| Force re-fetch of bad state | P12/P17 can be combined with TRANSTAB poison/UPDATE | Later instruction fetch or buffer access triggers a translation fault, similar to P18/P19/P22 |
| Increase memory/TLB pressure | P12/P16/P17 | The runner uses the large-buffer `memstress` profile for P12/P16; larger work-items or buffer size makes flush/lock effects more visible |

Pure P12 invalidation does not guarantee failure. It confirms cross-AS MMU
command authority using opcodes 0--5 supported by this G71 JM implementation.
If the goal is a visible fault, combine it with a configuration-breaking mode
instead of treating pure TLB invalidation as inherently destructive.

## Deployment

```bash
# 1. Build the unified MMIO module, user PoC, and observer
cd mmio-poc
make all

# 2. Copy to the target
scp -r . root@hikey960:/root/mmio-poc/

# 3. Run all 24 modes
ssh root@hikey960
cd /root/mmio-poc
./test_all_attacks.sh

# Or run one mode by number or exact catalog name. The standalone path keeps
# the same preflight, evidence capture, cleanup, cooldown, and recovery checks.
./test_all_attacks.sh --case 15
./test_all_attacks.sh -c 15
./test_all_attacks.sh --case job_resubmit

# The runner handles P1's hook-armed platform unbind/bind and clean recovery.

# 4. Inspect results
cat test_results/*/results.csv
cat test_results/*/test.log
```

## Result Directory Layout

```
test_results/
└── 20260630_120000/
    ├── test.log                    # full test log
    ├── results.csv                 # CSV summary with completion/outcome/attack_result
    ├── mode1_cap_spoof/
    │   ├── stdout.log              # user-poc output
    │   ├── insmod.err              # unified PoC/driver-transition stderr
    │   ├── dmesg.full.log          # complete dmesg snapshot at test end
    │   ├── dmesg.delta.log         # per-mode dmesg delta
    │   ├── dmesg.filtered.log      # key entries filtered from this mode's dmesg delta
    │   ├── attack_log.txt          # P1_FORGE and downstream checkpoints
    │   ├── gpuinfo.forged          # driver-visible identity under forgery
    │   ├── gpuinfo.clean           # identity after hook-free recovery
    │   └── report                  # detailed per-attack report
    ├── mode2_gpu_fingerprint/
    │   └── ...
    ├── mode23_va_disclosure/
    │   └── ...
    ├── mode24_as_status_busy/
    │   └── ...
    └── .../
```

## Notes

1. **Root is required**: `insmod` and `rmmod` need root privileges.
2. **The Mali driver must be loaded for runtime modes**: check that
   `/dev/mali0` exists. P1 deliberately unbinds and rebinds the platform
   device to intercept its first `GPU_ID` read, then repeats that cycle without
   the hook to restore clean cached properties.
3. **Cooldowns matter**: normal completion uses 3s; failures use recovery
   cooldown; timeouts use a longer recovery cooldown and the recovery probe to
   avoid reset-tail contamination. The suite stops rather than running the
   next PoC if recovery cannot be verified.
4. **Kernel return-probe support is required for P1/P24**:
   `CONFIG_KPROBES`, `CONFIG_KRETPROBES`, and matching Mali symbols must be
   available. The passive soft-stop observer remains optional.
5. **Disarm P24 promptly**: an unlimited `p24_count=0` keeps `AS_ACTIVE` forged
   until `mali_mmio_poc` is unloaded and may deliberately force a GPU reset.
6. **Adjust target_ms if needed**: on slower GPUs, increase `--target-ms` so the
   kernel stays alive long enough for injection.
