# PaDEx MMIO Profiler

Non-invasive profiler for ARM Mali GPU MMIO register access patterns. Supports both **JM** (Job Manager, e.g. Mali-G71 on HiKey960) and **CSF** (Command Stream Frontend, e.g. Mali-G610 on RK3588) architectures. Uses kprobes to hook the Mali driver's register read/write functions without modifying driver source. Supports tracing during driver probe via module load notifier.

> **Monorepo note.** This directory is the `profiler/` component of the PaDEx
> artifact. Paths below use `$PADEX_ROOT` for the repository root. After
> `./build/bootstrap.sh`, the OP-TEE tree is at `$PADEX_ROOT/build/optee/`.
> The `env/` directory (OpenCL headers and `libmali.so`) and the CSF kernel
> tree are local assets and are not committed.

Profiling is performed in up to four phases:
- **Phase 0** (optional): GPU driver probe-time MMIO tracing (`-k`)
- **Phase 1**: Idle GPU baseline (no workload)
- **Phase 2**: Sequential single-workload runs (21 Rodinia OpenCL benchmarks + 2 custom)
- **Phase 3** (optional): All workloads running in parallel (`-P`), compared against the sum of single runs to surface GPU contention effects

## Project Structure

```
profiler/
├── kmod/
│   ├── mmio_tracer.c          # Kernel module: kprobe hooks on Mali MMIO functions (JM/CSF)
│   └── Makefile
├── scripts/
│   ├── fetch_gpu_apps.sh      # Download Rodinia + build all OpenCL workloads
│   ├── profiler.sh            # Multi-phase profiler orchestrator (runs on target, POSIX sh)
│   └── analyze_results.sh     # Run analysis + plots on host (requires python3)
├── analysis/
│   ├── parse_trace.py         # Parse debugfs trace output to CSV/JSON (--csf flag)
│   ├── analyze.py             # Compare idle vs active, or single vs parallel (--parallel)
│   ├── visualize.py           # Generate plots (matplotlib, --parallel for contention)
│   ├── reg_enum_map.py        # JM register enum names (545 entries)
│   └── reg_enum_map_csf.py    # CSF register enum names (344 entries)
├── workloads/
│   ├── workloads.conf         # Workload definitions (auto-generated, uses ${BASE_DIR})
│   ├── bin/                   # Compiled benchmark binaries (aarch64)
│   │   └── kernels/           # OpenCL .cl kernel files
│   ├── data/                  # Input data (hotspot, nn, bfs, cfd, kmeans, ...)
│   └── build/                 # Build intermediates (Rodinia source, objects)
├── tests/fixtures/            # Small synthetic traces for host-side tests
├── Makefile
└── README.md
```

## Prerequisites

### Build Host

- Cross-compiler: `aarch64-none-linux-gnu-gcc` (default:
  `$PADEX_ROOT/build/optee/toolchains/aarch64/bin/`)
- Kernel source (JM): `$PADEX_ROOT/build/optee/linux` (ARM64 Linux 6.2,
  `CONFIG_MALI_CSF_SUPPORT` not set)
- Kernel source (CSF): `$PADEX_ROOT/build/optee/linux-csf` (ARM64 Linux 6.2,
  requires `CONFIG_MALI_CSF_SUPPORT=y`; this tree is not fetched by bootstrap)
- OpenCL headers: `$PADEX_ROOT/env/OpenCL-Headers/` (not committed)
- OpenCL library: `$PADEX_ROOT/env/OpenCL-Library/linux/` (Mali `libmali.so`,
  not committed)

### Target Kernel Config (`padex.conf`)

For profiler-only work, use `el1-driver/configs/padex-profiler.conf` (a full
config with `CONFIG_MALI_MIDGARD=m`) or apply
`el1-driver/configs/padex-profiler.fragment` to your kernel config. The
following options are required:

```
CONFIG_KPROBES=y                       # required for mmio_tracer kprobe hooks
CONFIG_MALI_MIDGARD=m                  # Mali driver as loadable module
# CONFIG_MALI_KUTF is not set          # disable test modules (block modpost)
# CONFIG_MALI_KUTF_IRQ_TEST is not set
# CONFIG_MALI_KUTF_CLK_RATE_TRACE is not set
# CONFIG_MALI_KUTF_MGM_INTEGRATION_TEST is not set
```

`CONFIG_KPROBES=y` auto-enables `CONFIG_KRETPROBES` and `CONFIG_KPROBES_ON_FTRACE` (all dependencies are already satisfied in the default config). KUTF test modules must be disabled because they fail modpost with an empty `Module.symvers`.

## Build

### Kernel Module

```bash
make                    # Build for JM GPU (Mali-G71/HiKey960, default)
make TARGET=csf         # Build for CSF GPU (Mali-G610/RK3588)
```

Override kernel source path: `make TARGET=csf KDIR_CSF=/path/to/csf-kernel`

Produces `kmod/mmio_tracer.ko` (ARM64). The same module source works for both JM and CSF — they share the same `kbase_reg_{read,write}{32,64}` functions.

### Mali Driver Module

```bash
cd "$PADEX_ROOT/build/optee/linux"
cp "$PADEX_ROOT/el1-driver/configs/padex-profiler.conf" padex.conf
cp padex.conf .config
make ARCH=arm64 CROSS_COMPILE="$PADEX_ROOT/build/optee/toolchains/aarch64/bin/aarch64-none-linux-gnu-" olddefconfig
make ARCH=arm64 CROSS_COMPILE="$PADEX_ROOT/build/optee/toolchains/aarch64/bin/aarch64-none-linux-gnu-" \
    M=drivers/gpu/arm/midgard KBUILD_MODPOST_WARN=1 modules
```

Produces `drivers/gpu/arm/midgard/mali_kbase.ko`.

### GPU Workloads

```bash
make workloads          # or: ./scripts/fetch_gpu_apps.sh
```

This will:
1. Download the Rodinia benchmark suite from GitHub
2. Cross-compile all 21 OpenCL benchmarks (backprop, bfs, b+tree, cfd, dwt2d, gaussian, heartwall, hotspot, hotspot3D, hybridsort, kmeans, lavaMD, leukocyte, lud, myocyte, nn, nw, particlefilter, pathfinder, srad, streamcluster)
3. Build 2 custom micro-benchmarks (cl_membw, cl_compute)
4. Generate input data for benchmarks that need it (hotspot, hotspot3D, nn, bfs, b+tree, cfd, kmeans)
5. Generate `workloads/workloads.conf`

## Usage on Target

Copy the entire `padex-profiler/` directory to the target board (HiKey960 / RK3588). The profiler script is POSIX sh compatible (`/bin/sh`) and all paths in `workloads.conf` use `${BASE_DIR}` so it works from any install location.

### Tracing During Driver Probe

To capture MMIO accesses during the Mali driver's probe phase, load `mmio_tracer.ko` **before** `mali_kbase.ko`. The module uses a kernel module notifier to detect when `mali_kbase` is loaded and registers kprobes at `MODULE_STATE_COMING` (before `init` runs):

```bash
# Load tracer first — it waits for mali_kbase
insmod mmio_tracer.ko enabled=1

# Load Mali driver — probes activate before probe() runs
insmod mali_kbase.ko

# All MMIO accesses during probe are captured
cat /sys/kernel/debug/mali_mmio/trace
```

### Running the Full Profiler

```bash
# Basic: idle baseline + sequential workloads (Phase 1-2)
./scripts/profiler.sh

# All phases: probe + idle + sequential + parallel (Phase 0-3)
./scripts/profiler.sh -k /path/to/mali_kbase.ko -P

# Probe tracing only (Phase 0-2)
./scripts/profiler.sh -k /path/to/mali_kbase.ko

# Parallel contention analysis (Phase 1-3)
./scripts/profiler.sh -P

# CSF GPU (Mali-G610 on RK3588) — auto-detected, or force with -c
./scripts/profiler.sh -c -P

# Custom options
./scripts/profiler.sh -d 60              # 60s idle capture
./scripts/profiler.sh -d 10 -p 1234      # filter by PID
./scripts/profiler.sh -o /tmp/my_results  # custom output dir
```

The profiler automatically mounts debugfs, loads/unloads modules, and runs all enabled phases.

#### Phase 0: Driver Probe Tracing (`-k`)

When `-k <mali_kbase.ko>` is specified, the profiler orchestrates the full probe lifecycle:
1. Unloads `mali_kbase` if currently loaded
2. Loads `mmio_tracer.ko` with `enabled=1` (registers module notifier, waits)
3. Loads `mali_kbase.ko` — kprobes activate at `MODULE_STATE_COMING` before `probe()` runs
4. Captures all probe-time MMIO accesses to `probe.trace`
5. Clears the buffer and continues with Phase 1 (idle), Phase 2 (workloads), etc.

#### Phase 1-2: Idle + Sequential Workloads

Always runs. Phase 1 captures a baseline trace with no GPU activity. Phase 2 runs each workload from `workloads.conf` one at a time, capturing a separate trace per workload.

#### Phase 3: Parallel Workloads (`-P`)

Launches all workloads simultaneously. Each workload runs in its own OS session (`setsid`) so the Mali driver assigns an independent `kbase_context` per workload, enabling the GPU job scheduler to perform cross-context soft-stop preemption. Events are drained continuously to disk via `/sys/kernel/debug/mali_mmio/stream` rather than buffered in the kernel ring buffer, so the trace is not bounded by ring buffer capacity. Results are saved to `results/<timestamp>/parallel/`. The `--parallel` flag in the analysis tools compares the sum of individual single-workload MMIO patterns against the actual parallel trace to surface GPU contention effects (extra MMU churn, power state thrashing, register starvation).

### Profiler Options

| Flag | Description | Default |
|------|-------------|---------|
| `-d <seconds>` | Idle phase capture duration | 30 |
| `-o <dir>` | Output directory | `results/<timestamp>` |
| `-w <file>` | Workload config file | `workloads/workloads.conf` |
| `-p <pid>` | Filter tracing by PID (-1 = all) | -1 |
| `-m <path>` | Path to `mmio_tracer.ko` | `kmod/mmio_tracer.ko` |
| `-k <path>` | Path to `mali_kbase.ko` — enables Phase 0 (probe tracing) | *(disabled)* |
| `-c` | Force CSF mode (auto-detected if not set) | *(auto)* |
| `-P` | Enable Phase 3: parallel workloads | *(disabled)* |

### Output Structure

```
results/<timestamp>/
├── probe.trace              # Phase 0: driver probe MMIO (if -k)
├── idle.trace               # Phase 1: idle baseline
├── <workload>.trace         # Phase 2: per-workload traces (21 benchmarks)
├── <workload>.stdout        # Phase 2: per-workload stdout/stderr
├── metadata.txt             # System info, GPU mode, workload list
├── profiler.log             # Execution log
├── report_<workload>.txt    # Generated analysis reports
└── parallel/                # Phase 3: parallel traces (if -P)
    ├── parallel_all.trace   # Combined trace (all workloads at once)
    ├── <workload>.stdout    # Per-workload stdout
    ├── pid_map.txt          # PID-to-workload mapping
    └── workloads.txt        # List of workloads in this run
```

### Manual Module Usage

```bash
# Load with tracing disabled
insmod kmod/mmio_tracer.ko

# Enable/disable at runtime
echo 1 > /sys/module/mmio_tracer/parameters/enabled
echo 0 > /sys/module/mmio_tracer/parameters/enabled

# Filter by PID
echo 1234 > /sys/module/mmio_tracer/parameters/filter_pid

# Read trace buffer (snapshot of current ring buffer contents)
cat /sys/kernel/debug/mali_mmio/trace

# Stream events continuously to disk (bypasses ring buffer size limit)
# Use this for long runs (e.g. parallel phase) that would overflow the ring buffer:
cat /sys/kernel/debug/mali_mmio/stream > parallel.trace &
DRAIN=$!
# ... run workloads ...
echo 0 > /sys/module/mmio_tracer/parameters/enabled
sleep 1   # flush residual events
kill $DRAIN

# Clear buffer
echo 1 > /sys/kernel/debug/mali_mmio/clear

# Check stats (event counts, missed probes)
cat /sys/kernel/debug/mali_mmio/stats

# Unload
rmmod mmio_tracer
```

## Analysis

Analysis runs on the **host machine** (not the target board, which has no Python). After profiling, copy results back from the target and run:

```bash
# Copy results from target
scp -r user@target:/path/to/padex-profiler/results/<timestamp> results/

# Run all analysis (auto-detects JM/CSF and parallel mode from metadata.txt)
./scripts/analyze_results.sh results/<timestamp>

# Skip plot generation (no matplotlib needed)
./scripts/analyze_results.sh results/<timestamp> --no-plots

# Force CSF mode or parallel analysis
./scripts/analyze_results.sh results/<timestamp> --csf
./scripts/analyze_results.sh results/<timestamp> --parallel
```

Or run individual tools directly:

```bash
# Compare idle vs all active workloads
python3 analysis/analyze.py results/<timestamp>/

# Compare idle vs a specific workload
python3 analysis/analyze.py results/<timestamp>/ --active gaussian.trace

# Single vs parallel contention analysis (requires -P profiling)
python3 analysis/analyze.py results/<timestamp>/ --parallel

# CSF GPU (Mali-G610+) — use --csf for correct register names
python3 analysis/analyze.py results/<timestamp>/ --csf

# Generate plots (requires matplotlib)
python3 analysis/visualize.py results/<timestamp>/
python3 analysis/visualize.py results/<timestamp>/ --parallel

# Parse a single trace to CSV
python3 analysis/parse_trace.py results/<timestamp>/idle.trace
```

### Analysis Output

**Idle vs Active** (default):
- **Summary table**: total accesses, reads/writes, R/W ratio, event rate
- **Register category breakdown**: GPU_CONTROL vs JOB_CONTROL vs MMU (JM) or + MMU_CONTROL / IPA_CONTROL / DOORBELL / USER (CSF)
- **Registers only in active**: registers that appear during workloads but not idle
- **Top registers by frequency delta**: which registers see the most increase
- **Cross-workload summary**: comparison across all benchmarks

**Single vs Parallel** (`--parallel`):
- **Sum-of-singles vs parallel**: compares expected (no-interference) aggregate against actual parallel trace
- **Per-category contention ratio**: parallel/singles ratio per category (>1.0 = contention amplification)
- **Contention-only registers**: registers that appear *only* under GPU contention
- **Top 20 amplified registers**: parallel count >> singles (contention overhead)
- **Top 20 suppressed registers**: singles >> parallel (GPU starvation)

### Plots (visualize.py)

**Standard plots** (per workload):
- Register access frequency comparison (idle vs active, log scale)
- MMIO access timeline (scatter: time vs register, colored by R/W)
- Register category distribution (pie charts)
- Read/Write ratio by category (bar chart)
- Access rate histogram (events per time bin)

**Parallel contention plots** (`--parallel`):
- Sum-of-singles vs parallel frequency (top 30 registers)
- Category distribution comparison (pie charts)
- Contention delta chart (amplified in red, suppressed in blue)
- Parallel timeline and access rate

## How It Works

### Kernel Module

The module hooks 5 functions in the Mali driver (shared by both JM and CSF) via kprobes/kretprobes:

| Function | Hook Type | Captures |
|----------|-----------|----------|
| `kbase_reg_read32` | kretprobe | reg_enum, return value |
| `kbase_reg_read64` | kretprobe | reg_enum, return value |
| `kbase_reg_read64_coherent` | kretprobe | reg_enum, return value |
| `kbase_reg_write32` | kprobe | reg_enum, write value |
| `kbase_reg_write64` | kprobe | reg_enum, write value |

Each event records: timestamp (ns), PID, process name, direction (R/W), width (32/64), register enum, value, caller address.

Events are stored in a fixed-size ring buffer (64K entries, ~3MB) and exported via debugfs. Two read interfaces are available: `/sys/kernel/debug/mali_mmio/trace` (snapshot of current buffer contents) and `/sys/kernel/debug/mali_mmio/stream` (blocking character stream that delivers events as they arrive, supporting `O_NONBLOCK` and `poll`/`select`). The stream interface allows multiple concurrent independent readers and is used by the parallel phase to drain events to disk without being bounded by ring buffer capacity.

### Module Load Notifier

When loaded before `mali_kbase`, the module registers a `register_module_notifier` callback. When `mali_kbase` reaches `MODULE_STATE_COMING` (symbols resolved, `init` not yet called), the callback registers all kprobes. This ensures probes are active before the driver's `probe()` function runs, capturing all probe-time MMIO accesses.

If `mali_kbase` is already loaded, probes are registered immediately at `insmod` time. If `mali_kbase` is later unloaded, the notifier automatically unregisters the probes.

### Register Classification

**JM** registers (from `mali_kbase_regmap_jm_enums.h`, 545 enums):

| Category | Enum Range | MMIO Offset | Description |
|----------|-----------|-------------|-------------|
| GPU_CONTROL | 0-76, 539-544 | 0x0000+ | GPU ID, power management, IRQ, shader/tiler/L2 state |
| JOB_CONTROL | 77-390 | 0x1000+ | Job IRQ, job slot 0-15 head/tail/command/status |
| MMU | 391-538 | 0x2000+ | MMU IRQ, address space 0-15 translation/fault |

**CSF** registers (from `mali_kbase_regmap_csf_enums.h`, 344 enums):

| Category | Enum Range | MMIO Offset | Description |
|----------|-----------|-------------|-------------|
| GPU_CONTROL | 0-62, 319-343 | 0x0000+ | GPU ID, power, IRQ, MCU control, shader/tiler/L2 |
| JOB_CONTROL | 63-66 | 0x1000+ | Job IRQ only (no job slots in CSF) |
| MMU_CONTROL | 67-214 | 0x2000+ | MMU IRQ, address space 0-15 translation/fault |
| USER | 215 | 0x10000 | LATEST_FLUSH |
| IPA_CONTROL | 216-254 | 0x40000+ | Power analysis counters |
| DOORBELL | 255-318 | 0x80000+ | 64 doorbell blocks |

Use the `--csf` flag in analysis tools to select the correct register map.

## Workloads

### Rodinia OpenCL Benchmarks (21)

| Benchmark | Type | Input |
|-----------|------|-------|
| backprop | Neural network training (backpropagation) | Self-generated (`4194304` neurons) |
| bfs | Graph BFS traversal | `data/bfs/graph1MW_6.txt` (1M nodes) |
| b+tree | B+ tree operations | `data/b+tree/mil.txt` + `command.txt` |
| cfd | Computational fluid dynamics (Euler) | `data/cfd/missile.domn.0.2M` |
| dwt2d | Discrete wavelet transform (2D) | Self-generated (`512x512`) |
| gaussian | Linear algebra (Gaussian elimination) | Self-generated (`-s 1024`) |
| heartwall | Medical imaging (heart wall tracking) | Requires AVI video file |
| hotspot | Physics simulation (thermal 2D) | `data/hotspot/temp_1024`, `power_1024` |
| hotspot3D | Physics simulation (thermal 3D) | `data/hotspot3D/power_512x8`, `temp_512x8` |
| hybridsort | Hybrid merge+bucket sort | Self-generated (random) |
| kmeans | K-means clustering | `data/kmeans/kdd_cup` (100K points) |
| lavaMD | Molecular dynamics | Self-generated (`-boxes1d 10`) |
| leukocyte | Medical imaging (leukocyte tracking) | Requires AVI video file |
| lud | LU decomposition | Self-generated (`-s 2048`) |
| myocyte | Cardiac myocyte simulation | Self-generated |
| nn | Nearest neighbor search | `data/nn/filelist.txt` + hurricane DBs |
| nw | Needleman-Wunsch alignment | Self-generated (`2048 10`) |
| particlefilter | Bayesian particle filter | Self-generated (`128x128x10`) |
| pathfinder | Dynamic programming | Self-generated |
| srad | Speckle reducing anisotropic diffusion | Self-generated (`502x458`) |
| streamcluster | Online stream clustering | Self-generated |

### Custom Micro-Benchmarks (2)

| Benchmark | Type | Input |
|-----------|------|-------|
| cl_membw | Memory bandwidth (copy/scale/add) | Self-generated |
| cl_compute | Compute throughput (FLOPS) | Self-generated |

Note: `heartwall` and `leukocyte` require AVI video files not included in the repository. They are compiled but skipped in `workloads.conf` if the data files are not present.
