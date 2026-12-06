# PaDEx EL3 firmware modifications

This directory contains the PaDEx changes to Trusted Firmware-A (TF-A) 2.6.
They implement the EL3 secure monitor and the lightweight EL2 shim that
together enforce the PaDEx shadow-MMIO policy.

## Base

| Component | Version |
|---|---|
| Trusted Firmware-A | 2.6 |
| Platform | HiKey960 (`plat/hisilicon/hikey960`) |
| OP-TEE HiKey960 manifest | 3.21.0 (`hikey960.xml`) |

## Patch series

| Patch | Area | What it does |
|---|---|---|
| `0001-bl31-add-PaDEx-shadow-MMIO-manager-and-atom-schedule.patch` | `bl31/`, `include/bl31/` | Shadow MMIO manager, atom scheduler, signature/secure/memory utilities, BL31 integration |
| `0002-bl31-add-PaDEx-TZASC-and-MCU-protection-model.patch` | `bl31/`, `include/bl31/` | TZC-400 identity model, context binding, MCU firmware measurement/lock model, host-testable protection core |
| `0003-services-add-PaDEx-EL2-shim-and-shadow-SMC-interface.patch` | `services/`, `include/services/` | EL2 exception vector, TTBR1_EL1 trap/validation, shadow SMC dispatch, std_svc registration |
| `0004-hikey960-integrate-PaDEx-secure-monitor-and-platform.patch` | HiKey960 platform, TZC, xlat, context management | Secure memory layout, platform setup, TZC/xlat changes, context management |

The `series` file gives the application order.

## EL3 / EL2 split

- **EL3 (BL31)** owns the Shadow MMIO Manager, the atom scheduler, the
  per-context shadow pool, and the policy SMCs. It validates context
  lifecycle, shadow binding, memory allocation, and MMIO submissions.
- **EL2 shim** sets `HCR_EL2.TVM` and traps writes to virtual memory control
  registers. `TTBR1_EL1` writes are forwarded to EL3 with the ESR/FAR/Rt
  syndrome; all other trapped registers are emulated in place by the shim
  without an SMC round-trip.
- **EL1 driver** records MMIO accesses and submits them to EL3 via SMC. The
  EL3 side decides whether to allow, prohibit, or delay/replay them.

## SMC interface

The public SMC IDs are in `include/services/shadow_svc.h`. The main groups
are:

| Group | Examples | Direction |
|---|---|---|
| Context lifecycle | `SHADOW_SVC_CTX_ALLOC`, `CTX_RELEASE`, `CTX_QUERY` | Normal world → EL3 |
| Shadow binding | `CTX_SHADOW_BIND`, `CTX_SHADOW_UNBIND` | Normal world → EL3 |
| Context memory | `CTX_MEM_ALLOC`, `CTX_MEM_FREE`, `CTX_MEM_ALLOC_TAG`, `CTX_MEM_FREE_TAG` | Normal world → EL3 |
| MMIO submission | `SHADOW_SVC_LOG_MMIO`, `LOG_AS_FULL`, `ENABLE_INTERRUPT`, `DISABLE_INTERRUPT` | Normal world → EL3 |
| Policy | `TZASC_BIND_CONTEXT`, `TZASC_UNBIND_CONTEXT`, `MCU_FW_MEASURE`, `MCU_FW_LOCK`, `MCU_FW_VERIFY` | Secure world only |
| DMA validation | `DMA_VALIDATE` | Normal world → EL3 (validation-only) |

See `services/std_svc/std_svc_setup.c` for the dispatcher and
`tests/host/protection_model/README.md` for the software model and its
deliberate hardware boundaries.

## Apply

```bash
# From a bootstrapped OP-TEE tree:
./el3-firmware/scripts/apply.sh build/optee/trusted-firmware-a

# Or let bootstrap do it:
./build/bootstrap.sh
```

## Build

```bash
./build/bootstrap.sh
./build/build-system.sh
```

The TF-A image is built as part of the OP-TEE HiKey960 stack.

## Host tests

The protection model is written to be testable without hardware:

```bash
make -C tests/host/protection_model TF_A=build/optee/trusted-firmware-a test
```

`padex_protection.c` compiles with `-DPADEX_HOST_TEST`, which replaces the
TF-A/architecture dependencies with host stubs.

## Source provenance

Generated from the `performance-prototype` tree at commit `4c04b33b2`, compared
against the `baseline` tree at commit `e99374a95`. This includes
`bl31/padex_protection.c` and `include/bl31/padex_protection.h`, which are newer
than the older `artifacts/src/trusted-firmware-a` snapshot.
