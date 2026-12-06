# Mali soft-stop kprobe observer

This directory contains an out-of-tree kprobe module for observing JM Mali
soft-stop/preempt behavior.

It is a passive observer. It does not trigger soft-stop by itself and it does
not access Mali driver private structures beyond logging raw function
arguments.

## Build

```sh
make baseline
make compare
```

Outputs:

- `mali_softstop_kprobe_baseline.ko`
- `mali_softstop_kprobe_compare.ko`

## Run

Load the module matching the running kernel:

```sh
insmod mali_softstop_kprobe_baseline.ko
```

Then run the OpenCL preempt test from `user-poc`:

```sh
../build/mali_user_poc opencl --processes 2 --contexts 1 --target-ms 1000 --work-items 1
```

Inspect the checkpoints:

```sh
dmesg | grep mali_softstop_kprobe
```

Useful lines:

- `softstop_request`: the JM scheduler requested a soft-stop.
- `softstop_issue`: the JM stop path reached the action helper with a
  soft-stop action.
- `summary`: counters printed when the module unloads.

Unload after a run:

```sh
rmmod mali_softstop_kprobe_baseline
```

## Parameters

- `trace_request=1`: hook `kbase_job_slot_softstop_swflags`.
- `trace_issue=1`: hook `kbasep_job_slot_soft_or_hard_stop_do_action` and only
  report soft-stop actions.
- `log_every=1`: print every soft-stop checkpoint. Set to `0` to count without
  printing per-event lines.

Example with per-event logging disabled:

```sh
insmod mali_softstop_kprobe_baseline.ko log_every=0
```
