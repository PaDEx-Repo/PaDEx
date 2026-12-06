# Mali user-space PoC

This directory contains a user-space test program for exercising Mali GPU access from user space.
It targets JM Mali kernels and carries the minimal ioctl UAPI definitions it needs locally, so the build does not depend on a baseline or compare kernel tree.

## Build

```sh
make
```

The default build uses:

- OpenCL headers and libraries from `$PADEX_ROOT/env` (not committed)
- the OP-TEE aarch64 toolchain from
  `$PADEX_ROOT/build/optee/toolchains/aarch64/bin`

The Makefile derives `OPENCL_INC` and `OPENCL_LIB` from
`OPENCL_ROOT=$PADEX_ROOT/env`, checks that `CL/cl.h` and `libOpenCL.so` exist
there, and links with `-l:libOpenCL.so` from that directory.

Override any path at build time, for example:

```sh
make OPENCL_ROOT=/path/to/opencl/env
```

## Run

Create a long-running OpenCL kernel:

```sh
./build/mali_user_poc opencl --processes 2 --contexts 1 --target-ms 1000 --work-items 1
```

The JM driver defaults in both checked kernel trees use
`DEFAULT_JS_SCHEDULING_PERIOD_NS=100000000` and
`DEFAULT_JS_SOFT_STOP_TICKS_CL=1`, so compute jobs are soft-stopped after the
first scheduler tick. In practice that means a preemption window of roughly
100ms-200ms. The OpenCL mode therefore defaults to an auto-tuned 1000ms kernel
target and two worker processes, each with one OpenCL context. This is intended
to create two independent Mali `kbase_context` objects, which is what the JM
`BASE_HW_ISSUE_9435` path checks before running the soft-stop timer. Use
`--iterations N` to bypass auto tuning when a fixed loop count is needed.

Some JM configurations suppress soft-stop checks for a single CL context, for
example the `BASE_HW_ISSUE_9435` path unless `js_softstop_always` is enabled in
debug builds. Multiple `cl_context` objects inside one process can still be
backed by one Mali driver context if the OpenCL runtime shares its `/dev/mali0`
connection. The default OpenCL mode therefore forks two worker processes. Each
worker completes calibration, signals a pipe barrier, waits for the parent to
release all workers, then enqueues and flushes its long kernel. Each worker then
acknowledges the completed flush through a second pipe. Only after every worker
has acknowledged does the parent print `opencl.process_attack_window`; the test
runner uses only this marker for injection timing.

Four workload profiles are available:

- `burn` is the original compute-heavy, deterministic workload.
- `memstress` walks a configurable large buffer and is used by P3/P12/P16 to
  keep page-table, TLB, and L2 traffic active.
- `replay` places an atomic execution counter before the deterministic burn
  loop. The normal execution must leave the counter at one; P15 replaying the
  same job chain increments it again, emits `opencl.replay_detected`, and is
  reported as a verification mismatch.
- `fault` writes through a controlled, page-aligned GPU virtual address that is
  expected to be unmapped (`0xdead0000` by default). It is used only by P23
  while its fault-register poller is already armed.

Examples:

```sh
./build/mali_user_poc opencl --profile memstress --buffer-mib 32 \
    --processes 2 --contexts 1 --target-ms 3000 --work-items 256

./build/mali_user_poc opencl --profile replay \
    --processes 1 --contexts 1 --target-ms 3000 --work-items 1

./build/mali_user_poc opencl --profile fault --fault-address 0xdead0000 \
    --processes 2 --contexts 1 --work-items 1 --no-verify
```

The `fault` profile is expected to fail or time out; it is a trigger for a
kernel-side disclosure check, not a normal correctness workload.

The `replay` profile initializes a device-side atomic counter to zero and
expects exactly one increment. P15 is confirmed only when the readback exceeds
one and emits `opencl.replay_detected`; a kernel `START` checkpoint or a victim
fault alone is not duplicate-execution evidence.

Soft-stop normally does not produce a visible `dev_info` or `dev_warn` line in
`dmesg`. The driver uses `dev_dbg("Soft-stop")`, JM ktrace events, and timeline
events such as `ATOM_SOFTSTOP_ISSUE`; these are only visible when the relevant
debug/trace path is enabled.

The OpenCL mode prints concise logs by default. It reports calibration timing,
selected iterations, main-kernel elapsed time, readback status, and a final
result line. Use `--verbose` to print all setup, enqueue, flush, and barrier
checkpoints.

Allocate Mali GPU memory through `/dev/mali0`, map the allocation into this process, and dump its contents:

```sh
./build/mali_user_poc ioctl --device /dev/mali0 --pages 1 --dump-bytes 256
```

Both modes print `[check:<name>]` lines. For OpenCL, the default useful
checkpoints are `opencl.process_spawn_begin`, `opencl.process_barrier_start`,
`opencl.autotune`, `opencl.concurrent_enqueue_begin`,
`opencl.process_attack_window`, `opencl.replay_counter_reset`,
`opencl.replay_observation_wait`, `opencl.finish`,
`opencl.readback`, `opencl.complete`, and `opencl.process_complete`. The final
`OpenCL result` line reports elapsed time and reminds that soft-stop/preempt
confirmation comes from the kprobe log. For ioctl, useful checkpoints include
`ioctl.open`, `ioctl.version`, `ioctl.mem_alloc`, `ioctl.mmap`,
`ioctl.sync_cpu_to_memory`, `ioctl.dump`, `ioctl.mem_free`, and
`ioctl.complete`.

The ioctl mode only reads memory allocated and mapped by this process through the public Mali UAPI. It cannot read arbitrary GPU virtual addresses: the JM driver validates `mmap`, `MEM_QUERY`, and `MEM_SYNC` against the current kbase context's region tracker, so addresses outside this process's allocations should fail instead of being exposed.

## Soft-stop/MMIO kprobe observer

`kprobe-kmod/` contains a passive kernel module that monitors whether the
OpenCL test reaches the JM soft-stop path.

Build both baseline and compare modules:

```sh
make kprobe
```

Load the module matching the running kernel before starting the OpenCL test:

```sh
insmod kprobe-kmod/mali_softstop_kprobe_baseline.ko
./build/mali_user_poc opencl --processes 2 --contexts 1 --target-ms 1000 --work-items 1
dmesg | grep mali_softstop_kprobe
rmmod mali_softstop_kprobe_baseline
```

`softstop_request` means the scheduler requested soft-stop. `softstop_issue`
means the JM stop path reached the helper with a soft-stop action. See
`kprobe-kmod/README.md` for module parameters.
