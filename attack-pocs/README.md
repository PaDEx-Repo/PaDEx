# Mali MMIO attack PoCs

This directory contains the HiKey960 Mali-G71 MMIO attack benchmark used to
exercise the 24 attack modes described in the PaDEx artifact. It includes the
kernel attack module, an OpenCL victim, a passive soft-stop observer, and the
test runner that captures per-case evidence and verifies recovery.

## Components

- `kmod-poc/`: unified baseline/compare kernel module for attack modes 1--24.
- `user-poc/`: OpenCL and Mali-UAPI victim workloads.
- `test_all_attacks.sh`: full-suite and single-case runner.
- `TEST_PLAN.md`: execution flow, evidence requirements, result
  classification, and recovery policy.

## Build

```sh
make all
```

This builds the baseline and comparison attack modules, the user-space PoC,
and both passive observer modules. The default paths expect the bootstrapped OP-TEE tree under
`$PADEX_ROOT/build/optee`. Override `KDIR_BASELINE`, `KDIR_COMPARE`, and
`CROSS_COMPILE` for other layouts. See the component READMEs for details.

Remove all generated build outputs with:

```sh
make clean
```

## Run on HiKey960

The attack runner requires root privileges and intentionally performs
destructive GPU operations. Use a module built for the kernel and Mali driver
running on the target.

```sh
./test_all_attacks.sh
./test_all_attacks.sh -c 15
./test_all_attacks.sh --case job_resubmit
```

The single-case path retains the same preflight, evidence capture, cleanup,
cooldown, and recovery checks as the full suite. Results are written under
`test_results/` on the target and are intentionally not source artifacts.

## Documentation

- [Test plan](TEST_PLAN.md)
- [Kernel attack module](kmod-poc/README.md)
- [User-space victim](user-poc/README.md)
- [Soft-stop observer](user-poc/kprobe-kmod/README.md)

An offline build verifies source compatibility only. Runtime attack effects,
victim outcomes, and recovery claims require the corresponding HiKey960 test
logs.
