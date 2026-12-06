#!/usr/bin/env python3
"""
PaDEx MMIO Visualizer

Generates publication-quality plots of Mali GPU MMIO register access patterns.

Plots:
  Per-workload:
    - Register access frequency (vs probe baseline)
    - MMIO access timeline (scatter, colored by R/W)
    - Register category breakdown (stacked bar)
    - Access rate over time (histogram)

  Cross-workload comparison:
    - Total events / unique registers / R:W ratio / event rate
    - Category-level heatmap across all workloads
    - Top-N register heatmap across all workloads

  Parallel contention:
    - Singles vs parallel frequency
    - Contention delta (amplified vs suppressed)

Usage:
    python3 visualize.py <results_dir> [--parallel] [--parallel-dir DIR] [--csf]
"""

import sys
import argparse
from pathlib import Path
from collections import Counter, defaultdict

try:
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    import matplotlib.ticker as ticker
    from matplotlib.colors import LogNorm
    import numpy as np
    HAS_MATPLOTLIB = True
except ImportError:
    HAS_MATPLOTLIB = False
    print("WARNING: matplotlib not installed. Install with: pip3 install matplotlib",
          file=sys.stderr)

from parse_trace import parse_trace_file, categorize_reg, set_regmap_mode


_PADEX_CATEGORY = {}

for i in range(1, 7):
    _PADEX_CATEGORY[i] = "Global-Probe"
for i in range(28, 35):
    _PADEX_CATEGORY[i] = "Global-Probe"
for i in range(35, 51):
    _PADEX_CATEGORY[i] = "Global-Probe"
_PADEX_CATEGORY[51] = "Global-Probe"
_PADEX_CATEGORY[52] = "Global-Probe"
_PADEX_CATEGORY[53] = "Global-Probe"
_PADEX_CATEGORY[69] = "Global-Probe"
_PADEX_CATEGORY[544] = "Global-Probe"

_PADEX_CATEGORY[0]  = "Global-Runtime"
_PADEX_CATEGORY[11] = "Global-Runtime"
_PADEX_CATEGORY[7]  = "Global-Runtime"
_PADEX_CATEGORY[8]  = "Global-Runtime"
_PADEX_CATEGORY[9]  = "Global-Runtime"
_PADEX_CATEGORY[10] = "Global-Runtime"
_PADEX_CATEGORY[12] = "Global-Runtime"
_PADEX_CATEGORY[13] = "Global-Runtime"
_PADEX_CATEGORY[26] = "Global-Runtime"
_PADEX_CATEGORY[27] = "Global-Runtime"
_PADEX_CATEGORY[73] = "Global-Runtime"
_PADEX_CATEGORY[74] = "Global-Runtime"
_PADEX_CATEGORY[75] = "Global-Runtime"
_PADEX_CATEGORY[76] = "Global-Runtime"
_PADEX_CATEGORY[70] = "Global-Runtime"

_PADEX_CATEGORY[57] = "Shared-Command"
_PADEX_CATEGORY[58] = "Shared-Command"
_PADEX_CATEGORY[59] = "Shared-Command"
_PADEX_CATEGORY[60] = "Shared-Command"
_PADEX_CATEGORY[61] = "Shared-Command"
_PADEX_CATEGORY[62] = "Shared-Command"
for slot in range(16):
    base = 87 + slot * 19
    _PADEX_CATEGORY[base + 5]  = "Shared-Command"
    _PADEX_CATEGORY[base + 16] = "Shared-Command"
for as_no in range(16):
    _PADEX_CATEGORY[398 + as_no * 9] = "Shared-Command"
_PADEX_CATEGORY[78]  = "Shared-Command"
_PADEX_CATEGORY[392] = "Shared-Command"

for slot in range(16):
    base = 87 + slot * 19
    _PADEX_CATEGORY[base + 11] = "Shared-Config"
    _PADEX_CATEGORY[base + 12] = "Shared-Config"
    _PADEX_CATEGORY[base + 13] = "Shared-Config"
    _PADEX_CATEGORY[base + 14] = "Shared-Config"
    _PADEX_CATEGORY[base + 17] = "Shared-Config"
for as_no in range(16):
    off = 395 + as_no * 9
    _PADEX_CATEGORY[off + 0] = "Shared-Config"
    _PADEX_CATEGORY[off + 1] = "Shared-Config"
    _PADEX_CATEGORY[off + 2] = "Shared-Config"
    _PADEX_CATEGORY[off + 7] = "Shared-Config"
_PADEX_CATEGORY[79]  = "Shared-Config"
_PADEX_CATEGORY[393] = "Shared-Config"

_PADEX_CATEGORY[54] = "Shared-Status"
_PADEX_CATEGORY[55] = "Shared-Status"
_PADEX_CATEGORY[56] = "Shared-Status"
_PADEX_CATEGORY[63] = "Shared-Status"
_PADEX_CATEGORY[64] = "Shared-Status"
_PADEX_CATEGORY[65] = "Shared-Status"
_PADEX_CATEGORY[66] = "Shared-Status"
_PADEX_CATEGORY[67] = "Shared-Status"
_PADEX_CATEGORY[68] = "Shared-Status"
_PADEX_CATEGORY[77] = "Shared-Status"
_PADEX_CATEGORY[80] = "Shared-Status"
_PADEX_CATEGORY[81] = "Shared-Status"
_PADEX_CATEGORY[391] = "Shared-Status"
_PADEX_CATEGORY[394] = "Shared-Status"
for slot in range(16):
    base = 87 + slot * 19
    _PADEX_CATEGORY[base + 0]  = "Shared-Status"
    _PADEX_CATEGORY[base + 1]  = "Shared-Status"
    _PADEX_CATEGORY[base + 2]  = "Shared-Status"
    _PADEX_CATEGORY[base + 3]  = "Shared-Status"
    _PADEX_CATEGORY[base + 6]  = "Shared-Status"
for as_no in range(16):
    _PADEX_CATEGORY[401 + as_no * 9] = "Shared-Status"


def _func_category(reg_enum):
    return _PADEX_CATEGORY.get(reg_enum, "Shared-Status")


PALETTE = {
    "Global-Probe":   "#bdbdbd",
    "Global-Runtime": "#2c7bb6",
    "Shared-Command": "#d7191c",
    "Shared-Config":  "#fdae61",
    "Shared-Status":  "#1a9641",
}

CAT_ORDER = [
    "Global-Runtime", "Global-Probe", "Shared-Command",
    "Shared-Config", "Shared-Status",
]


def _setup_style():
    """Configure matplotlib for publication-quality figures."""
    plt.rcParams.update({
        'font.family': 'serif',
        'font.serif': ['Times New Roman', 'DejaVu Serif', 'serif'],
        'font.size': 9,
        'axes.titlesize': 10,
        'axes.labelsize': 9,
        'xtick.labelsize': 8,
        'ytick.labelsize': 8,
        'legend.fontsize': 8,
        'figure.dpi': 200,
        'savefig.dpi': 200,
        'savefig.bbox': 'tight',
        'axes.spines.top': False,
        'axes.spines.right': False,
        'axes.grid': True,
        'grid.alpha': 0.3,
        'grid.linewidth': 0.5,
        'axes.axisbelow': True,
    })



def plot_frequency_vs_probe(probe_records, active_records, output_path,
                            active_name="workload"):
    """Grouped bar chart: workload register frequency vs probe baseline."""
    probe_freq = Counter(r['reg_name'] for r in probe_records)
    active_freq = Counter(r['reg_name'] for r in active_records)

    top_regs = [r for r, _ in active_freq.most_common(25)]
    for r, _ in probe_freq.most_common(10):
        if r not in top_regs:
            top_regs.append(r)
    top_regs = top_regs[:30]

    probe_vals = [probe_freq.get(r, 0) for r in top_regs]
    active_vals = [active_freq.get(r, 0) for r in top_regs]

    fig, ax = plt.subplots(figsize=(7.0, 3.2))
    x = np.arange(len(top_regs))
    w = 0.38

    ax.bar(x - w / 2, probe_vals, w, label='Probe', color='#636363',
           edgecolor='white', linewidth=0.3)
    ax.bar(x + w / 2, active_vals, w, label=active_name, color='#d7191c',
           edgecolor='white', linewidth=0.3)

    ax.set_ylabel('Access count')
    ax.set_xticks(x)
    ax.set_xticklabels(top_regs, rotation=55, ha='right', fontsize=6)
    ax.set_yscale('symlog', linthresh=10)
    ax.legend(frameon=True, fancybox=False, edgecolor='#cccccc')
    ax.set_title(f'Register Access Frequency — {active_name}', fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_timeline(records, output_path, label=""):
    """Scatter: MMIO accesses over time, colored by R/W."""
    if not records:
        return

    ts = np.array([r['ftrace_ts'] for r in records])
    enums = np.array([r['reg_enum'] for r in records])
    dirs = np.array([r['direction'] for r in records])
    t0 = ts.min()
    ts = ts - t0

    fig, ax = plt.subplots(figsize=(7.0, 2.8))

    mask_r = dirs == 'R'
    mask_w = dirs == 'W'
    if mask_r.any():
        ax.scatter(ts[mask_r], enums[mask_r], s=0.15, alpha=0.25,
                   c='#2c7bb6', label='Read', rasterized=True)
    if mask_w.any():
        ax.scatter(ts[mask_w], enums[mask_w], s=0.15, alpha=0.25,
                   c='#d7191c', label='Write', rasterized=True)

    ax.set_xlabel('Elapsed time (s)')
    ax.set_ylabel('Register enum')
    ax.set_title(f'MMIO Access Timeline — {label}', fontweight='bold')
    ax.legend(markerscale=15, frameon=True, fancybox=False, edgecolor='#cccccc')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_category_bar(records, output_path, name="workload"):
    """Stacked horizontal bar: functional category breakdown."""
    if not records:
        return

    cat_freq = Counter(_func_category(r['reg_enum']) for r in records)
    total = sum(cat_freq.values())

    cats = [c for c in CAT_ORDER if cat_freq.get(c, 0) > 0]
    vals = [cat_freq[c] for c in cats]
    colors = [PALETTE[c] for c in cats]

    fig, ax = plt.subplots(figsize=(7.0, 1.4))
    left = 0
    for c, v, col in zip(cats, vals, colors):
        pct = 100.0 * v / total
        bar = ax.barh(0, v, left=left, color=col, edgecolor='white',
                      linewidth=0.3, label=f'{c} ({pct:.1f}%)')
        left += v

    ax.set_yticks([])
    ax.set_xlabel('Access count')
    ax.set_title(f'Functional Category Breakdown — {name} ({total:,} events)',
                 fontweight='bold')
    ax.legend(loc='upper center', bbox_to_anchor=(0.5, -0.3),
              ncol=3, frameon=False, fontsize=7)

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_access_rate(records, output_path, label="", bin_size=0.1):
    """Histogram: events per time bin."""
    if not records or len(records) < 2:
        return

    ts = np.array([r['ftrace_ts'] for r in records])
    t0 = ts.min()
    ts = ts - t0
    duration = ts.max()

    if duration < bin_size:
        return

    n_bins = max(int(duration / bin_size), 1)
    if n_bins > 2000:
        bin_size = duration / 2000
        n_bins = 2000

    fig, ax = plt.subplots(figsize=(7.0, 2.2))
    ax.hist(ts, bins=n_bins, color='#2c7bb6', edgecolor='none', alpha=0.85)
    ax.set_xlabel('Elapsed time (s)')
    ax.set_ylabel(f'Events / {bin_size:.2g}s')
    ax.set_title(f'MMIO Event Rate — {label}', fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")



def plot_cross_workload_summary(workload_stats, output_path):
    """4-panel figure: total events, unique regs, R:W ratio, event rate."""
    names = [s['name'] for s in workload_stats]
    totals = [s['total'] for s in workload_stats]
    unique = [s['unique_regs'] for s in workload_stats]
    rw = [s['rw_ratio'] for s in workload_stats]
    rates = [s['rate'] for s in workload_stats]

    fig, axes = plt.subplots(2, 2, figsize=(7.5, 6.0))

    ax = axes[0, 0]
    colors = ['#d7191c' if t > 100000 else '#2c7bb6' for t in totals]
    ax.barh(names, totals, color=colors, edgecolor='white', linewidth=0.3)
    ax.set_xlabel('Total MMIO events')
    ax.set_title('(a) Total Events', fontweight='bold')
    ax.set_xscale('log')

    ax = axes[0, 1]
    ax.barh(names, unique, color='#1a9641', edgecolor='white', linewidth=0.3)
    ax.set_xlabel('Unique registers accessed')
    ax.set_title('(b) Register Diversity', fontweight='bold')
    ax.set_xlim(0, max(unique) * 1.15)

    ax = axes[1, 0]
    colors_rw = ['#d7191c' if r > 5 else '#fdae61' if r > 3 else '#2c7bb6'
                 for r in rw]
    ax.barh(names, rw, color=colors_rw, edgecolor='white', linewidth=0.3)
    ax.set_xlabel('Read / Write ratio')
    ax.set_title('(c) Read/Write Ratio', fontweight='bold')

    ax = axes[1, 1]
    ax.barh(names, rates, color='#756bb1', edgecolor='white', linewidth=0.3)
    ax.set_xlabel('Events/s')
    ax.set_title('(d) MMIO Event Rate', fontweight='bold')
    ax.set_xscale('log')

    for ax in axes.flat:
        ax.tick_params(axis='y', labelsize=6)
        ax.invert_yaxis()

    fig.suptitle('Cross-Workload MMIO Profile Comparison',
                 fontweight='bold', fontsize=11)
    fig.tight_layout(rect=[0, 0, 1, 0.96])
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_category_heatmap(workload_stats, output_path):
    """Heatmap: functional category fraction per workload."""
    names = [s['name'] for s in workload_stats]
    cats = [c for c in CAT_ORDER
            if any(s['cat_freq'].get(c, 0) > 0 for s in workload_stats)]

    mat = np.zeros((len(names), len(cats)))
    for i, s in enumerate(workload_stats):
        total = max(s['total'], 1)
        for j, c in enumerate(cats):
            mat[i, j] = 100.0 * s['cat_freq'].get(c, 0) / total

    fig, ax = plt.subplots(figsize=(5.5, 0.3 * len(names) + 1.5))
    im = ax.imshow(mat, aspect='auto', cmap='YlOrRd')

    ax.set_xticks(range(len(cats)))
    ax.set_xticklabels(cats, rotation=40, ha='right', fontsize=7)
    ax.set_yticks(range(len(names)))
    ax.set_yticklabels(names, fontsize=6)

    for i in range(len(names)):
        for j in range(len(cats)):
            v = mat[i, j]
            if v >= 1.0:
                color = 'white' if v > 50 else 'black'
                ax.text(j, i, f'{v:.0f}', ha='center', va='center',
                        fontsize=5, color=color)

    cbar = fig.colorbar(im, ax=ax, shrink=0.6, pad=0.02)
    cbar.set_label('% of events', fontsize=8)
    ax.set_title('Functional Category Distribution (% per workload)',
                 fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_register_heatmap(workload_data, output_path, top_n=25):
    """Heatmap: top-N registers by total count across workloads (log scale)."""
    global_freq = Counter()
    for name, recs in workload_data.items():
        global_freq += Counter(r['reg_name'] for r in recs)
    top_regs = [r for r, _ in global_freq.most_common(top_n)]

    names = sorted(workload_data.keys())
    mat = np.zeros((len(names), len(top_regs)))
    for i, wname in enumerate(names):
        freq = Counter(r['reg_name'] for r in workload_data[wname])
        for j, reg in enumerate(top_regs):
            mat[i, j] = freq.get(reg, 0)

    mat_log = np.log10(mat + 1)

    fig, ax = plt.subplots(figsize=(8.0, 0.3 * len(names) + 1.8))
    im = ax.imshow(mat_log, aspect='auto', cmap='viridis')

    ax.set_xticks(range(len(top_regs)))
    ax.set_xticklabels(top_regs, rotation=55, ha='right', fontsize=6)
    ax.set_yticks(range(len(names)))
    ax.set_yticklabels(names, fontsize=6)

    cbar = fig.colorbar(im, ax=ax, shrink=0.6, pad=0.02)
    cbar.set_label('log$_{10}$(count + 1)', fontsize=8)
    ax.set_title(f'Top-{top_n} Register Access Heatmap (log scale)',
                 fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")



def plot_parallel_frequency(single_data, parallel_records, output_path,
                            par_label="Parallel"):
    """Grouped bar: aggregate singles vs parallel, top registers."""
    single_freq = Counter()
    for recs in single_data.values():
        single_freq += Counter(r['reg_name'] for r in recs)
    par_freq = Counter(r['reg_name'] for r in parallel_records)

    combined = single_freq + par_freq
    top_regs = [r for r, _ in combined.most_common(25)]

    s_vals = np.array([single_freq.get(r, 0) for r in top_regs])
    p_vals = np.array([par_freq.get(r, 0) for r in top_regs])

    fig, ax = plt.subplots(figsize=(7.0, 3.2))
    x = np.arange(len(top_regs))
    w = 0.38

    ax.bar(x - w / 2, s_vals, w, label='Sum of singles', color='#2c7bb6',
           edgecolor='white', linewidth=0.3)
    ax.bar(x + w / 2, p_vals, w, label=par_label, color='#d7191c',
           edgecolor='white', linewidth=0.3)

    ax.set_ylabel('Access count')
    ax.set_xticks(x)
    ax.set_xticklabels(top_regs, rotation=55, ha='right', fontsize=6)
    ax.set_yscale('symlog', linthresh=10)
    ax.legend(frameon=True, fancybox=False, edgecolor='#cccccc')
    ax.set_title(f'Register Frequency — Singles vs {par_label}',
                 fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_contention_delta(single_data, parallel_records, output_path,
                          par_label="Parallel"):
    """Horizontal diverging bar: contention amplification / suppression."""
    single_freq = Counter()
    for recs in single_data.values():
        single_freq += Counter(r['reg_name'] for r in recs)
    par_freq = Counter(r['reg_name'] for r in parallel_records)

    all_regs = set(single_freq.keys()) | set(par_freq.keys())
    deltas = {r: par_freq.get(r, 0) - single_freq.get(r, 0) for r in all_regs}

    sorted_d = sorted(deltas.items(), key=lambda x: x[1], reverse=True)
    top_amp = [(r, d) for r, d in sorted_d[:12] if d > 0]
    top_sup = [(r, d) for r, d in sorted_d if d < 0][-12:]
    top_sup.reverse()
    items = top_amp + top_sup

    if not items:
        return

    labels = [r for r, _ in items]
    values = np.array([d for _, d in items])
    colors = ['#d7191c' if v > 0 else '#2c7bb6' for v in values]

    fig, ax = plt.subplots(figsize=(6.5, max(3.5, len(items) * 0.28)))
    ax.barh(range(len(items)), values, color=colors, edgecolor='white',
            linewidth=0.3)
    ax.set_yticks(range(len(items)))
    ax.set_yticklabels(labels, fontsize=7)
    ax.axvline(x=0, color='black', linewidth=0.6)
    ax.set_xlabel(f'$\\Delta$ count ({par_label} $-$ singles)')
    ax.set_title(f'Contention Delta — {par_label}', fontweight='bold')
    ax.invert_yaxis()

    ax.text(0.98, 0.02, 'Red = amplified under contention\nBlue = suppressed',
            transform=ax.transAxes, fontsize=6, va='bottom', ha='right',
            bbox=dict(boxstyle='round,pad=0.3', facecolor='white',
                      edgecolor='#cccccc', alpha=0.9))

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")


def plot_parallel_category_comparison(single_data, parallel_records, output_path,
                                      par_label="Parallel"):
    """Grouped bar: category-level comparison singles vs parallel."""
    single_cat = Counter()
    for recs in single_data.values():
        single_cat += Counter(_func_category(r['reg_enum']) for r in recs)
    par_cat = Counter(_func_category(r['reg_enum']) for r in parallel_records)

    cats = [c for c in CAT_ORDER
            if single_cat.get(c, 0) > 0 or par_cat.get(c, 0) > 0]

    s_vals = np.array([single_cat.get(c, 0) for c in cats])
    p_vals = np.array([par_cat.get(c, 0) for c in cats])

    fig, ax = plt.subplots(figsize=(7.0, 3.0))
    x = np.arange(len(cats))
    w = 0.38

    ax.bar(x - w / 2, s_vals, w, label='Sum of singles', color='#2c7bb6',
           edgecolor='white', linewidth=0.3)
    ax.bar(x + w / 2, p_vals, w, label=par_label, color='#d7191c',
           edgecolor='white', linewidth=0.3)

    ax.set_ylabel('Access count')
    ax.set_xticks(x)
    ax.set_xticklabels(cats, rotation=30, ha='right', fontsize=7)
    ax.set_yscale('symlog', linthresh=100)
    ax.legend(frameon=True, fancybox=False, edgecolor='#cccccc')
    ax.set_title(f'Category Comparison — Singles vs {par_label}',
                 fontweight='bold')

    fig.tight_layout()
    fig.savefig(output_path)
    plt.close(fig)
    print(f"  {output_path.name}")



def _compute_workload_stats(name, records):
    """Compute summary stats for a single workload."""
    if not records:
        return {
            'name': name, 'total': 0, 'reads': 0, 'writes': 0,
            'rw_ratio': 0, 'unique_regs': 0, 'rate': 0,
            'cat_freq': {},
        }
    reads = sum(1 for r in records if r['direction'] == 'R')
    writes = sum(1 for r in records if r['direction'] == 'W')
    regs = set(r['reg_enum'] for r in records)
    cat_freq = Counter(_func_category(r['reg_enum']) for r in records)

    if len(records) >= 2:
        dur = records[-1]['ftrace_ts'] - records[0]['ftrace_ts']
        rate = len(records) / dur if dur > 0 else 0
    else:
        rate = 0

    return {
        'name': name,
        'total': len(records),
        'reads': reads,
        'writes': writes,
        'rw_ratio': reads / max(writes, 1),
        'unique_regs': len(regs),
        'rate': rate,
        'cat_freq': dict(cat_freq),
    }


def main():
    if not HAS_MATPLOTLIB:
        print("Error: matplotlib required. Install: pip3 install matplotlib")
        sys.exit(1)

    parser = argparse.ArgumentParser(description='Visualize Mali MMIO profiles')
    parser.add_argument('results_dir', help='Directory containing trace files')
    parser.add_argument('--idle', default='idle.trace')
    parser.add_argument('--active', nargs='*',
                        help='Active trace file(s) (default: all non-idle)')
    parser.add_argument('--parallel', action='store_true',
                        help='Generate single-vs-parallel comparison plots')
    parser.add_argument('--parallel-dir',
                        help='Path to parallel traces directory')
    parser.add_argument('--csf', action='store_true',
                        help='Use CSF register map (Mali-G610+)')
    parser.add_argument('--plots-dir',
                        help='Output directory for plots (default: <results_dir>/plots)')
    args = parser.parse_args()

    set_regmap_mode(csf=args.csf)
    _setup_style()

    results_dir = Path(args.results_dir)
    plots_dir = Path(args.plots_dir) if args.plots_dir else results_dir / "plots"
    plots_dir.mkdir(parents=True, exist_ok=True)

    probe_path = results_dir / "probe.trace"
    if probe_path.exists():
        print(f"Parsing probe trace...")
        probe_records = parse_trace_file(str(probe_path))
        print(f"  Probe: {len(probe_records)} events")
    else:
        probe_records = []

    skip = {args.idle, "probe.trace"}
    if args.active:
        active_files = [results_dir / f for f in args.active]
    else:
        active_files = [f for f in sorted(results_dir.glob("*.trace"))
                        if f.name not in skip]

    workload_data = {}
    workload_stats = []
    for af in active_files:
        recs = parse_trace_file(str(af))
        name = af.stem
        workload_data[name] = recs
        workload_stats.append(_compute_workload_stats(name, recs))

    workload_stats.sort(key=lambda s: s['total'], reverse=True)

    print("\n--- Per-workload plots ---")
    for name, recs in sorted(workload_data.items()):
        if not recs:
            continue
        print(f"  {name} ({len(recs)} events)")
        plot_frequency_vs_probe(probe_records, recs,
                                plots_dir / f"freq_{name}.png", name)
        plot_timeline(recs, plots_dir / f"timeline_{name}.png", name)
        plot_category_bar(recs, plots_dir / f"category_{name}.png", name)
        plot_access_rate(recs, plots_dir / f"rate_{name}.png", name)

    if len(workload_stats) > 1:
        print("\n--- Cross-workload comparison ---")
        plot_cross_workload_summary(workload_stats,
                                    plots_dir / "cross_summary.png")
        plot_category_heatmap(workload_stats,
                              plots_dir / "cross_category_heatmap.png")
        plot_register_heatmap(workload_data,
                              plots_dir / "cross_register_heatmap.png")

    if probe_records:
        print("\n--- Probe plots ---")
        plot_timeline(probe_records, plots_dir / "timeline_probe.png", "Probe")
        plot_category_bar(probe_records, plots_dir / "category_probe.png",
                          "Probe")

    if args.parallel:
        if args.parallel_dir:
            parallel_dir = Path(args.parallel_dir)
        else:
            parallel_dir = results_dir / "parallel"
        parallel_trace = parallel_dir / "parallel_all.trace"

        par_name = parallel_dir.name
        suffix = "" if par_name == "parallel" else f"_{par_name}"
        par_label = "Parallel" if par_name == "parallel" else par_name

        if not parallel_trace.exists():
            print(f"\nWARNING: No parallel trace at {parallel_trace}")
        else:
            print(f"\n--- Parallel contention plots ({par_name}) ---")
            par_recs = parse_trace_file(str(parallel_trace))
            print(f"  {par_label}: {len(par_recs)} events")

            plot_parallel_frequency(
                workload_data, par_recs,
                plots_dir / f"parallel_freq{suffix}.png", par_label)
            plot_contention_delta(
                workload_data, par_recs,
                plots_dir / f"contention_delta{suffix}.png", par_label)
            plot_parallel_category_comparison(
                workload_data, par_recs,
                plots_dir / f"parallel_category{suffix}.png", par_label)
            plot_timeline(
                par_recs,
                plots_dir / f"timeline_parallel{suffix}.png", par_label)
            plot_access_rate(
                par_recs,
                plots_dir / f"rate_parallel{suffix}.png", par_label)

    print(f"\nAll plots saved to: {plots_dir}/")


if __name__ == '__main__':
    main()
