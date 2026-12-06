# PaDEx EL1 driver modifications

This directory contains the PaDEx changes to the EL1 Linux kernel and the ARM
Mali Midgard GPU driver. The changes implement the EL1 half of the PaDEx
design: per-context shadow MMIO, context-level secure memory, MMIO
interception/recording/replay, and the SMC calls into the EL3 secure monitor.

## Base

| Component | Version |
|---|---|
| Linux | 6.2.0-rc3 |
| ARM Mali DDK | r48p0-01eac0 (`BX304L01B-SW-99002-r48p0-01eac0`) |
| OP-TEE HiKey960 manifest | 3.21.0 (`hikey960.xml`) |

The patch series applies on top of a tree that already contains the Mali DDK
kernel overlay (`driver/product/kernel/*`). The DDK is proprietary and is not
redistributed here; `build/bootstrap.sh` downloads it from ARM or accepts a
local tarball.

## Patch series

| Patch | Area | What it does |
|---|---|---|
| `0001-arm64-add-PaDEx-secure-memory-and-page-table-trampol.patch` | `arch/arm64` | Secure memory carveout, page-table trampoline, per-CPU secure stack, SMP setup |
| `0002-kernel-reserve-PaDEx-CMA-pool-and-DMA-carveout.patch` | `mm`, `kernel/dma`, `init`, `drivers/char` | Reserves the PaDEx CMA pool and DMA carveout, exposes the secure memory range |
| `0003-arm64-dts-describe-PaDEx-GPU-carveout-on-HiKey960.patch` | DTS | Describes the GPU register window and reserved carveout on HiKey960 |
| `0004-mali-add-PaDEx-shadow-MMIO-core.patch` | Mali `shadow/` | Shadow MMIO pool, context manager, SMC wrapper, debugfs, metrics |
| `0005-mali-integrate-PaDEx-context-manager-and-MMIO-shadow.patch` | Mali driver | Hooks context open/close, memory allocation, MMIO access, job submission, PM, MMU, and IRQ paths |

The `series` file gives the application order.

## Apply

```bash
# From a bootstrapped OP-TEE tree:
./el1-driver/scripts/apply.sh build/optee/linux

# Or let bootstrap do it:
./build/bootstrap.sh
```

The script first checks `git apply --check`, then applies each patch. It skips
patches that are already applied.

## Kernel configuration

- `configs/padex-prototype.conf`: full config used by the performance
  prototype (`CONFIG_MALI_MIDGARD=y`).
- `configs/padex-profiler.conf`: full config for profiler-only work
  (`CONFIG_MALI_MIDGARD=m`, kprobes enabled).
- `configs/padex-profiler.fragment`: minimal options if you start from a stock
  defconfig.

The OP-TEE HiKey960 build merges `linux/padex.conf` as the final kconfig
fragment. `build/bootstrap.sh` installs the prototype config there.

## Build

```bash
./build/bootstrap.sh
./build/build-system.sh
```

Or manually:

```bash
make -C build/optee/build -j"$(nproc)"
```

## Source provenance

The patch series was generated from the `performance-prototype` tree at commit
`4c04b33b2`, compared against the `baseline` tree at commit `e99374a95`. The
series includes the uncommitted fixes present in the prototype tree at release
time (`hi3660-hikey960.dts` and `mali_kbase_irq_linux.c`).

## License

GPL-2.0-only for PaDEx-original code. The Mali driver retains ARM's
GPL-2.0 WITH Linux-syscall-note headers and copyright notices.
