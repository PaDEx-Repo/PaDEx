#!/usr/bin/env python3
"""
Regenerate the PaDEx EL1/EL3 patch series from the baseline and prototype
source trees.

This is a maintainer tool, not part of the runtime build. It expects the
original source layout:

    PaDEx/
    ├── baseline/                 # pristine Linux + TF-A snapshots
    ├── performance-prototype/    # PaDEx-modified trees
    └── PaDEx/                    # this artifact repository

Override with:
    BASELINE_ROOT=/path/to/baseline
    PROTOTYPE_ROOT=/path/to/performance-prototype
    PADEX_ROOT=/path/to/PaDEx

Usage:
    python3 build/tools/generate-patches.py
"""

import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BASELINE = Path(os.environ.get("BASELINE_ROOT", ROOT.parent / "baseline"))
PROTOTYPE = Path(os.environ.get("PROTOTYPE_ROOT", ROOT.parent / "performance-prototype"))
TMP = Path(os.environ.get("PATCHGEN_TMP", "/tmp/padex-patchgen"))


def run(cmd, cwd=None):
    r = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True)
    if r.returncode != 0:
        print(r.stdout)
        print(r.stderr, file=sys.stderr)
        raise SystemExit(f"command failed: {cmd}")
    return r


def copy_one(src: Path, dst: Path):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def make_series(name, base_root, target_root, groups, out_dir, base_label):
    print(f"== {name} ==")
    if not base_root.is_dir() or not target_root.is_dir():
        raise SystemExit(
            f"missing source tree: {base_root} or {target_root}\n"
            "set BASELINE_ROOT / PROTOTYPE_ROOT"
        )
    if TMP.exists():
        shutil.rmtree(TMP)
    TMP.mkdir(parents=True)
    run(["git", "init", "-q"], cwd=TMP)
    run(["git", "config", "user.name", "PaDEx"], cwd=TMP)
    run(["git", "config", "user.email", "padex@example.com"], cwd=TMP)

    all_files = [f for _, files in groups for f in files]
    for rel in all_files:
        src = base_root / rel
        if src.is_file():
            copy_one(src, TMP / rel)
    run(["git", "add", "-A"], cwd=TMP)
    run(["git", "commit", "-q", "-m", f"baseline: {base_label}"], cwd=TMP)
    base_commit = run(["git", "rev-parse", "HEAD"], cwd=TMP).stdout.strip()

    for subject, files in groups:
        for rel in files:
            src = target_root / rel
            dst = TMP / rel
            if src.is_file():
                copy_one(src, dst)
            elif dst.exists():
                dst.unlink()
        run(["git", "add", "-A"], cwd=TMP)
        run(["git", "commit", "-q", "-m", subject], cwd=TMP)

    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)
    run(["git", "format-patch", "--no-signature", "-o", str(out_dir),
         f"{base_commit}..HEAD"], cwd=TMP)
    patches = sorted(p.name for p in out_dir.glob("*.patch"))
    (out_dir / "series").write_text("\n".join(patches) + "\n")
    print(f"generated {len(patches)} patches in {out_dir}")
    for p in patches:
        print(" ", p)


LINUX_GROUPS = [
    ("arm64: add PaDEx secure memory and page-table trampoline", [
        "arch/arm64/include/asm/pgtable.h",
        "arch/arm64/include/asm/pgtable-trampoline.h",
        "arch/arm64/kernel/smp.c",
        "arch/arm64/mm/Makefile",
        "arch/arm64/mm/secure_mem.c",
    ]),
    ("kernel: reserve PaDEx CMA pool and DMA carveout", [
        "drivers/char/mem.c",
        "init/main.c",
        "kernel/dma/contiguous.c",
        "mm/cma.c",
    ]),
    ("arm64: dts: describe PaDEx GPU carveout on HiKey960", [
        "arch/arm64/boot/dts/hisilicon/hi3660-gpu.dtsi",
        "arch/arm64/boot/dts/hisilicon/hi3660-hikey960.dts",
    ]),
    ("mali: add PaDEx shadow MMIO core", [
        "drivers/gpu/arm/midgard/shadow/asm_util.S",
        "drivers/gpu/arm/midgard/shadow/Kbuild",
        "drivers/gpu/arm/midgard/shadow/padex_core_mgr.c",
        "drivers/gpu/arm/midgard/shadow/padex_core_mgr.h",
        "drivers/gpu/arm/midgard/shadow/shadow_debug.c",
        "drivers/gpu/arm/midgard/shadow/shadow_debug.h",
        "drivers/gpu/arm/midgard/shadow/shadow_debugfs.c",
        "drivers/gpu/arm/midgard/shadow/shadow_debugfs.h",
        "drivers/gpu/arm/midgard/shadow/shadow_gpu_mmio.c",
        "drivers/gpu/arm/midgard/shadow/shadow_gpu_mmio.h",
        "drivers/gpu/arm/midgard/shadow/shadow_metrics.c",
        "drivers/gpu/arm/midgard/shadow/shadow_metrics.h",
        "drivers/gpu/arm/midgard/shadow/shadow_smc_call.S",
        "drivers/gpu/arm/midgard/shadow/shadow_smc_call.h",
    ]),
    ("mali: integrate PaDEx context manager and MMIO shadowing", [
        "drivers/gpu/arm/Kconfig",
        "drivers/gpu/arm/midgard/Kbuild",
        "drivers/gpu/arm/midgard/Kconfig",
        "drivers/gpu/arm/midgard/Makefile",
        "drivers/gpu/arm/midgard/arbiter/mali_kbase_arbif.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_debug_job_fault_backend.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_irq_linux.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_jm_hw.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_jm_rb.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_js_backend.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_pm_backend.c",
        "drivers/gpu/arm/midgard/backend/gpu/mali_kbase_pm_driver.c",
        "drivers/gpu/arm/midgard/context/backend/mali_kbase_context_csf.c",
        "drivers/gpu/arm/midgard/context/backend/mali_kbase_context_jm.c",
        "drivers/gpu/arm/midgard/context/mali_kbase_context.c",
        "drivers/gpu/arm/midgard/debug/backend/mali_kbase_debug_ktrace_codes_jm.h",
        "drivers/gpu/arm/midgard/device/backend/mali_kbase_device_hw_jm.c",
        "drivers/gpu/arm/midgard/device/mali_kbase_device.c",
        "drivers/gpu/arm/midgard/hw_access/backend/mali_kbase_hw_access_real_hw.c",
        "drivers/gpu/arm/midgard/jm/mali_kbase_jm_defs.h",
        "drivers/gpu/arm/midgard/mali_kbase_core_linux.c",
        "drivers/gpu/arm/midgard/mali_kbase_debug_job_fault.c",
        "drivers/gpu/arm/midgard/mali_kbase_defs.h",
        "drivers/gpu/arm/midgard/mali_kbase_gpuprops.c",
        "drivers/gpu/arm/midgard/mali_kbase_jd.c",
        "drivers/gpu/arm/midgard/mali_kbase_js.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem_linux.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem_migrate.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem_pool.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem_pool_group.c",
        "drivers/gpu/arm/midgard/mali_kbase_mem_pool_group.h",
        "drivers/gpu/arm/midgard/mali_kbase_regs_history_debugfs.c",
        "drivers/gpu/arm/midgard/mali_kbase_softjobs.c",
        "drivers/gpu/arm/midgard/mali_kbase_sync_file.c",
        "drivers/gpu/arm/midgard/mmu/backend/mali_kbase_mmu_jm.c",
        "drivers/gpu/arm/midgard/mmu/mali_kbase_mmu.c",
        "drivers/gpu/arm/midgard/mmu/mali_kbase_mmu_hw_direct.c",
        "drivers/gpu/arm/midgard/platform/Kconfig",
        "include/uapi/gpu/arm/midgard/mali_kbase_ioctl.h",
    ]),
]

TFA_GROUPS = [
    ("bl31: add PaDEx shadow MMIO manager and atom scheduler", [
        "bl31/atom_sched.c",
        "bl31/bl31.mk",
        "bl31/bl31_main.c",
        "bl31/mem_util.c",
        "bl31/secure_util.c",
        "bl31/shadow_mgmt.c",
        "bl31/shadow_util.c",
        "bl31/signature_util.c",
        "include/bl31/atom_sched.h",
        "include/bl31/list.h",
        "include/bl31/mem_util.h",
        "include/bl31/mmio_util.h",
        "include/bl31/secure_util.h",
        "include/bl31/shadow_mgmt.h",
        "include/bl31/shadow_util.h",
        "include/bl31/signature_util.h",
    ]),
    ("bl31: add PaDEx TZASC and MCU protection model", [
        "bl31/padex_protection.c",
        "include/bl31/padex_protection.h",
    ]),
    ("services: add PaDEx EL2 shim and shadow SMC interface", [
        "services/el2_shim/el2_shim.h",
        "services/el2_shim/el2_shim_svc.c",
        "services/el2_shim/aarch64/el2_shim_exceptions.S",
        "include/services/shadow_svc.h",
        "services/std_svc/std_svc_setup.c",
    ]),
    ("hikey960: integrate PaDEx secure monitor and platform layout", [
        "plat/hisilicon/hikey960/aarch64/hikey960_common.c",
        "plat/hisilicon/hikey960/hikey960_bl2_setup.c",
        "plat/hisilicon/hikey960/hikey960_bl31_setup.c",
        "plat/hisilicon/hikey960/hikey960_bl_common.c",
        "plat/hisilicon/hikey960/include/platform_def.h",
        "plat/hisilicon/hikey960/platform.mk",
        "drivers/arm/tzc/tzc400.c",
        "lib/xlat_tables_v2/xlat_tables_context.c",
        "lib/xlat_tables_v2/xlat_tables_core.c",
        "lib/el3_runtime/aarch64/context_mgmt.c",
        "include/arch/aarch64/arch.h",
        "include/lib/smccc.h",
    ]),
]


def main():
    make_series(
        "el1-driver",
        BASELINE / "linux",
        PROTOTYPE / "linux",
        LINUX_GROUPS,
        ROOT / "el1-driver" / "patches",
        "Linux 6.2-rc3 + Mali r48p0-01eac0",
    )
    make_series(
        "el3-firmware",
        BASELINE / "trusted-firmware-a",
        PROTOTYPE / "trusted-firmware-a",
        TFA_GROUPS,
        ROOT / "el3-firmware" / "patches",
        "TF-A 2.6",
    )


if __name__ == "__main__":
    main()
