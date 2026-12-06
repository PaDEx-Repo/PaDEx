#!/usr/bin/env python3
"""
PaDEx MMIO Analyzer

Compares idle vs task-running GPU MMIO access patterns, and evaluates
concurrent workload contention effects.

Analysis dimensions:
  1. Register access frequency (which registers are hot/cold)
  2. Unique registers (only seen during GPU tasks vs only idle)
  3. Read/Write ratio per register category
  4. Temporal patterns (access rate over time, burst detection)
  5. Value analysis (power state transitions, status changes)

Usage:
    python3 analyze.py <results_dir>
    python3 analyze.py <results_dir> --idle idle.trace --active gaussian.trace
    python3 analyze.py <results_dir> --parallel
    python3 analyze.py <results_dir> --consolidated
    python3 analyze.py <results_dir> --concurrent-eval [--concurrent-dir concurrent_evaluation/evaluation]
"""

import sys
import argparse
from pathlib import Path
from collections import Counter, defaultdict
from parse_trace import parse_trace_file, categorize_reg, set_regmap_mode


JM_JS_COMMAND_NEXT_ENUMS = frozenset(103 + i * 19 for i in range(16))
JM_JS_COMMAND_NEXT_NAMES = {
    103 + i * 19: f"JS{i}__COMMAND_NEXT" for i in range(16)
}
CSF_DOORBELL_ENUMS = frozenset(range(255, 319))
JS_COMMAND_START = 0x01

CONCURRENT_GROUPS = [
    ("group1_lavaMD_nn",         ["lavaMD", "nn"]),
    ("group2_lavaMD_pathfinder",  ["lavaMD", "pathfinder"]),
    ("group3_lavaMD_hotspot3D",   ["lavaMD", "hotspot3D"]),
    ("group4_lavaMD_lud",         ["lavaMD", "lud"]),
    ("group5_lavaMD_gaussian",    ["lavaMD", "gaussian"]),
]


def count_job_commits(records, csf=False):
    """Count GPU job commits in a trace.

    JM:  number of W events to JSn_COMMAND_NEXT with value 0x01
    CSF: number of W events to any DOORBELL register

    Returns a dict with:
        total:        total commit count
        by_slot:      {slot_index: count} (JM only) / {doorbell: count} (CSF)
        by_comm:      {comm: count} — submitter (typically a kworker for JM)
        by_pid:       {pid: count}
    """
    total = 0
    by_slot = Counter()
    by_comm = Counter()
    by_pid = Counter()

    for r in records:
        if r['direction'] != 'W':
            continue
        re_enum = r['reg_enum']
        if csf:
            if re_enum in CSF_DOORBELL_ENUMS:
                total += 1
                by_slot[re_enum] += 1
                by_comm[r['comm']] += 1
                by_pid[r['pid']] += 1
        else:
            if re_enum in JM_JS_COMMAND_NEXT_ENUMS and r['value'] == JS_COMMAND_START:
                slot = (re_enum - 103) // 19
                total += 1
                by_slot[slot] += 1
                by_comm[r['comm']] += 1
                by_pid[r['pid']] += 1

    return {
        "total": total,
        "by_slot": dict(by_slot),
        "by_comm": dict(by_comm),
        "by_pid": dict(by_pid),
    }


def read_jobs_file(path):
    """Read a .jobs file produced by the kernel module.

    Returns (total, {comm: count}) or (None, {}) if missing/empty.
    The .jobs file format:
        # PaDEx Job Commit Counts (per process)
        # comm count
        <comm> <count>
        ...
        # total: N commits from M processes
    """
    p = Path(path)
    if not p.exists():
        return None, {}
    by_comm = {}
    total = 0
    found_total_line = False
    try:
        with open(p) as f:
            for line in f:
                line = line.strip()
                if not line:
                    continue
                if line.startswith("# total:"):
                    found_total_line = True
                    parts = line.split()
                    for tok in parts:
                        if tok.isdigit():
                            total = int(tok)
                            break
                    continue
                if line.startswith("#"):
                    continue
                parts = line.split()
                if len(parts) >= 2 and parts[-1].isdigit():
                    by_comm[" ".join(parts[:-1])] = int(parts[-1])
    except OSError:
        return None, {}
    if not found_total_line and not by_comm:
        return None, {}
    if not total and by_comm:
        total = sum(by_comm.values())
    return total, by_comm


def format_job_commit_section(jc, kmod_total=None, kmod_by_comm=None,
                               header="Job Commit Analysis", csf=False):
    """Render the job-commit block of a report."""
    lines = []
    lines.append(f"\n--- {header} ---")
    lines.append(f"  Total job commits (from trace): {jc['total']}")
    if kmod_total is not None:
        agree = "✓" if kmod_total == jc['total'] else "MISMATCH"
        lines.append(f"  Total job commits (from kmod .jobs file): {kmod_total}  [{agree}]")

    if jc['total'] == 0:
        lines.append("  (no GPU jobs were committed during this trace)")
        return "\n".join(lines)

    if csf:
        lines.append(f"\n  Doorbells used: {len(jc['by_slot'])}")
        top = sorted(jc['by_slot'].items(), key=lambda x: -x[1])[:8]
        for db, cnt in top:
            lines.append(f"    DOORBELL[{db - 255}] (enum {db}): {cnt}")
    else:
        lines.append(f"\n  Job slots used: {len(jc['by_slot'])}")
        for slot in sorted(jc['by_slot']):
            lines.append(f"    JS{slot}: {jc['by_slot'][slot]} commits")

    lines.append(f"\n  Submitting processes (writers of JSn_COMMAND_NEXT):")
    by_comm = sorted(jc['by_comm'].items(), key=lambda x: -x[1])
    for comm, cnt in by_comm[:10]:
        lines.append(f"    {comm:<24} {cnt}")
    if len(by_comm) > 10:
        lines.append(f"    ... +{len(by_comm) - 10} more")

    if kmod_by_comm:
        lines.append(f"\n  kmod .jobs file (per-process counts):")
        for comm, cnt in sorted(kmod_by_comm.items(), key=lambda x: -x[1])[:10]:
            lines.append(f"    {comm:<24} {cnt}")

    return "\n".join(lines)




def compute_stats(records, label="", csf=False):
    """Compute summary statistics for a set of MMIO records."""
    if not records:
        return {
            "label": label, "total": 0, "reads": 0, "writes": 0,
            "rw_ratio": 0, "unique_regs": 0, "reg_freq": Counter(),
            "reg_names": {}, "cat_freq": {}, "cat_rw": {},
            "duration_s": 0, "rate_per_s": 0, "pids": set(), "comms": set(),
            "job_commits": {"total": 0, "by_slot": {}, "by_comm": {}, "by_pid": {}},
        }

    reads = [r for r in records if r['direction'] == 'R']
    writes = [r for r in records if r['direction'] == 'W']

    reg_freq = Counter(r['reg_enum'] for r in records)
    reg_names = {r['reg_enum']: r['reg_name'] for r in records}

    cat_freq = Counter(r['reg_category'] for r in records)
    cat_rw = defaultdict(lambda: {'R': 0, 'W': 0})
    for r in records:
        cat_rw[r['reg_category']][r['direction']] += 1

    if len(records) >= 2:
        duration = records[-1]['ftrace_ts'] - records[0]['ftrace_ts']
        rate = len(records) / duration if duration > 0 else 0
    else:
        duration = 0
        rate = 0

    pids = set(r['pid'] for r in records)
    comms = set(r['comm'] for r in records)

    job_commits = count_job_commits(records, csf=csf)

    return {
        "label": label,
        "total": len(records),
        "reads": len(reads),
        "writes": len(writes),
        "rw_ratio": len(reads) / max(len(writes), 1),
        "unique_regs": len(reg_freq),
        "reg_freq": reg_freq,
        "reg_names": reg_names,
        "cat_freq": dict(cat_freq),
        "cat_rw": dict(cat_rw),
        "duration_s": duration,
        "rate_per_s": rate,
        "pids": pids,
        "comms": comms,
        "job_commits": job_commits,
    }


def compare_idle_active(idle_stats, active_stats, csf=False,
                         active_jobs_kmod=None):
    """Compare idle and active profiles and produce a diff report."""
    report = []
    report.append("=" * 70)
    report.append(f"PaDEx MMIO Profile Comparison: Idle vs {active_stats.get('label', 'Active')}")
    report.append("=" * 70)

    report.append("\n--- Summary ---")
    report.append(f"{'Metric':<30} {'Idle':>15} {'Active':>15} {'Delta':>15}")
    report.append("-" * 75)

    metrics = [
        ("Total accesses", "total"),
        ("Reads", "reads"),
        ("Writes", "writes"),
        ("R/W ratio", "rw_ratio"),
        ("Unique registers", "unique_regs"),
        ("Duration (s)", "duration_s"),
        ("Rate (events/s)", "rate_per_s"),
    ]
    for name, key in metrics:
        iv = idle_stats.get(key, 0)
        av = active_stats.get(key, 0)
        if isinstance(iv, float):
            delta = av - iv
            report.append(f"{name:<30} {iv:>15.2f} {av:>15.2f} {delta:>+15.2f}")
        else:
            delta = av - iv
            report.append(f"{name:<30} {iv:>15} {av:>15} {delta:>+15}")

    report.append("\n--- Access by Register Category ---")
    all_cats = set(list(idle_stats.get("cat_freq", {}).keys()) +
                   list(active_stats.get("cat_freq", {}).keys()))
    report.append(f"{'Category':<20} {'Idle':>10} {'Active':>10} {'Delta':>10}")
    report.append("-" * 50)
    for cat in sorted(all_cats):
        iv = idle_stats.get("cat_freq", {}).get(cat, 0)
        av = active_stats.get("cat_freq", {}).get(cat, 0)
        report.append(f"{cat:<20} {iv:>10} {av:>10} {av-iv:>+10}")

    report.append("\n--- Read/Write Ratio by Category ---")
    report.append(f"{'Category':<20} {'Idle R/W':>15} {'Active R/W':>15}")
    report.append("-" * 50)
    for cat in sorted(all_cats):
        irw = idle_stats.get("cat_rw", {}).get(cat, {'R': 0, 'W': 0})
        arw = active_stats.get("cat_rw", {}).get(cat, {'R': 0, 'W': 0})
        ir = irw['R'] / max(irw['W'], 1)
        ar = arw['R'] / max(arw['W'], 1)
        report.append(f"{cat:<20} {ir:>15.2f} {ar:>15.2f}")

    idle_regs = set(idle_stats.get("reg_freq", {}).keys())
    active_regs = set(active_stats.get("reg_freq", {}).keys())
    active_only = active_regs - idle_regs
    idle_only = idle_regs - active_regs

    reg_names = {**idle_stats.get("reg_names", {}), **active_stats.get("reg_names", {})}

    report.append(f"\n--- Registers ONLY in Active ({len(active_only)}) ---")
    for reg in sorted(active_only):
        name = reg_names.get(reg, f"REG_{reg}")
        freq = active_stats["reg_freq"][reg]
        report.append(f"  {reg:>4}: {name:<40} (count: {freq})")

    report.append(f"\n--- Registers ONLY in Idle ({len(idle_only)}) ---")
    for reg in sorted(idle_only):
        name = reg_names.get(reg, f"REG_{reg}")
        freq = idle_stats["reg_freq"][reg]
        report.append(f"  {reg:>4}: {name:<40} (count: {freq})")

    report.append("\n--- Top 20 Registers by Frequency Increase (Active vs Idle) ---")
    deltas = {}
    for reg in active_regs | idle_regs:
        iv = idle_stats.get("reg_freq", {}).get(reg, 0)
        av = active_stats.get("reg_freq", {}).get(reg, 0)
        deltas[reg] = av - iv

    sorted_deltas = sorted(deltas.items(), key=lambda x: x[1], reverse=True)[:20]
    report.append(f"{'Reg':>6} {'Name':<40} {'Idle':>8} {'Active':>8} {'Delta':>8}")
    report.append("-" * 72)
    for reg, delta in sorted_deltas:
        name = reg_names.get(reg, f"REG_{reg}")
        iv = idle_stats.get("reg_freq", {}).get(reg, 0)
        av = active_stats.get("reg_freq", {}).get(reg, 0)
        report.append(f"{reg:>6} {name:<40} {iv:>8} {av:>8} {delta:>+8}")

    report.append("\n--- Processes ---")
    report.append(f"  Idle:   {', '.join(sorted(idle_stats.get('comms', set()))) or 'none'}")
    report.append(f"  Active: {', '.join(sorted(active_stats.get('comms', set()))) or 'none'}")

    jc = active_stats.get('job_commits', {"total": 0})
    kmod_total = None
    kmod_by_comm = None
    if active_jobs_kmod is not None:
        kmod_total, kmod_by_comm = active_jobs_kmod
    report.append(format_job_commit_section(
        jc, kmod_total=kmod_total, kmod_by_comm=kmod_by_comm,
        header=f"Job Commits — {active_stats.get('label', 'active')}", csf=csf))

    return "\n".join(report)




def aggregate_single_stats(stats_list):
    """Sum individual single-workload stats into an expected aggregate.

    This represents what you would expect if the workloads ran independently
    with zero interference — a naive sum of their MMIO patterns.
    """
    agg = {
        "label": "single_sum",
        "total": 0, "reads": 0, "writes": 0,
        "unique_regs": 0, "reg_freq": Counter(),
        "reg_names": {}, "cat_freq": Counter(),
        "cat_rw": defaultdict(lambda: {'R': 0, 'W': 0}),
        "duration_s": 0, "rate_per_s": 0,
        "pids": set(), "comms": set(),
    }
    for st in stats_list:
        agg["total"] += st["total"]
        agg["reads"] += st["reads"]
        agg["writes"] += st["writes"]
        agg["reg_freq"] += st["reg_freq"]
        agg["reg_names"].update(st["reg_names"])
        for cat, cnt in st.get("cat_freq", {}).items():
            agg["cat_freq"][cat] += cnt
        for cat, rw in st.get("cat_rw", {}).items():
            agg["cat_rw"][cat]['R'] += rw['R']
            agg["cat_rw"][cat]['W'] += rw['W']
        agg["pids"] |= st.get("pids", set())
        agg["comms"] |= st.get("comms", set())

    job_total = 0
    job_by_slot = Counter()
    for st in stats_list:
        jc = st.get("job_commits", {"total": 0, "by_slot": {}})
        job_total += jc.get("total", 0)
        for slot, cnt in jc.get("by_slot", {}).items():
            job_by_slot[slot] += cnt
    agg["job_commits"] = {
        "total": job_total,
        "by_slot": dict(job_by_slot),
        "by_comm": {},
        "by_pid": {},
    }

    agg["rw_ratio"] = agg["reads"] / max(agg["writes"], 1)
    agg["unique_regs"] = len(agg["reg_freq"])
    agg["cat_freq"] = dict(agg["cat_freq"])
    agg["cat_rw"] = dict(agg["cat_rw"])
    return agg


def compare_single_vs_parallel(single_stats_list, parallel_stats, csf=False):
    """Compare aggregated single-run stats against actual parallel-run stats.

    Highlights GPU contention effects: extra register activity, new registers,
    changed category distribution, and rate differences.
    """
    agg = aggregate_single_stats(single_stats_list)
    par = parallel_stats

    report = []
    report.append("=" * 78)
    report.append("PaDEx MMIO Profile: Single (Sequential) vs Parallel Workloads")
    report.append("=" * 78)
    report.append(f"\nSingle runs included ({len(single_stats_list)}):")
    for st in single_stats_list:
        report.append(f"  {st['label']:<30} {st['total']:>6} events")

    report.append(f"\n--- Summary ---")
    report.append(f"{'Metric':<30} {'Sum-of-Singles':>15} {'Parallel':>15} {'Delta':>15}")
    report.append("-" * 75)

    metrics = [
        ("Total accesses", "total"),
        ("Reads", "reads"),
        ("Writes", "writes"),
        ("R/W ratio", "rw_ratio"),
        ("Unique registers", "unique_regs"),
        ("Duration (s)", "duration_s"),
        ("Rate (events/s)", "rate_per_s"),
    ]
    for name, key in metrics:
        sv = agg.get(key, 0)
        pv = par.get(key, 0)
        if isinstance(sv, float) or isinstance(pv, float):
            sv, pv = float(sv), float(pv)
            delta = pv - sv
            report.append(f"{name:<30} {sv:>15.2f} {pv:>15.2f} {delta:>+15.2f}")
        else:
            delta = pv - sv
            report.append(f"{name:<30} {sv:>15} {pv:>15} {delta:>+15}")

    report.append("\n--- Access by Register Category ---")
    all_cats = set(list(agg.get("cat_freq", {}).keys()) +
                   list(par.get("cat_freq", {}).keys()))
    report.append(f"{'Category':<20} {'Singles':>10} {'Parallel':>10} {'Delta':>10} {'Ratio':>10}")
    report.append("-" * 60)
    for cat in sorted(all_cats):
        sv = agg.get("cat_freq", {}).get(cat, 0)
        pv = par.get("cat_freq", {}).get(cat, 0)
        ratio = pv / sv if sv > 0 else float('inf') if pv > 0 else 1.0
        report.append(f"{cat:<20} {sv:>10} {pv:>10} {pv-sv:>+10} {ratio:>10.2f}x")

    report.append("\n--- Read/Write Ratio by Category ---")
    report.append(f"{'Category':<20} {'Singles R/W':>15} {'Parallel R/W':>15}")
    report.append("-" * 50)
    for cat in sorted(all_cats):
        srw = agg.get("cat_rw", {}).get(cat, {'R': 0, 'W': 0})
        prw = par.get("cat_rw", {}).get(cat, {'R': 0, 'W': 0})
        sr = srw['R'] / max(srw['W'], 1)
        pr = prw['R'] / max(prw['W'], 1)
        report.append(f"{cat:<20} {sr:>15.2f} {pr:>15.2f}")

    single_regs = set(agg.get("reg_freq", {}).keys())
    par_regs = set(par.get("reg_freq", {}).keys())
    par_only = par_regs - single_regs
    single_only = single_regs - par_regs

    reg_names = {**agg.get("reg_names", {}), **par.get("reg_names", {})}

    report.append(f"\n--- Registers ONLY in Parallel Run ({len(par_only)}) ---")
    report.append("(These registers appear only under GPU contention)")
    for reg in sorted(par_only):
        name = reg_names.get(reg, f"REG_{reg}")
        freq = par["reg_freq"][reg]
        report.append(f"  {reg:>4}: {name:<40} (count: {freq})")

    report.append(f"\n--- Registers ONLY in Single Runs ({len(single_only)}) ---")
    report.append("(These registers disappear under parallel scheduling)")
    for reg in sorted(single_only):
        name = reg_names.get(reg, f"REG_{reg}")
        freq = agg["reg_freq"][reg]
        report.append(f"  {reg:>4}: {name:<40} (count: {freq})")

    report.append("\n--- Top 20 Registers by Contention Amplification ---")
    report.append("(Parallel count much higher than sum-of-singles → contention overhead)")
    deltas = {}
    for reg in par_regs | single_regs:
        sv = agg.get("reg_freq", {}).get(reg, 0)
        pv = par.get("reg_freq", {}).get(reg, 0)
        deltas[reg] = pv - sv

    sorted_deltas = sorted(deltas.items(), key=lambda x: x[1], reverse=True)[:20]
    report.append(f"{'Reg':>6} {'Name':<40} {'Singles':>8} {'Parallel':>8} {'Delta':>8}")
    report.append("-" * 72)
    for reg, delta in sorted_deltas:
        name = reg_names.get(reg, f"REG_{reg}")
        sv = agg.get("reg_freq", {}).get(reg, 0)
        pv = par.get("reg_freq", {}).get(reg, 0)
        report.append(f"{reg:>6} {name:<40} {sv:>8} {pv:>8} {delta:>+8}")

    report.append("\n--- Top 20 Registers by Contention Suppression ---")
    report.append("(Single count much higher than parallel → starved under contention)")
    sorted_deltas_neg = sorted(deltas.items(), key=lambda x: x[1])[:20]
    report.append(f"{'Reg':>6} {'Name':<40} {'Singles':>8} {'Parallel':>8} {'Delta':>8}")
    report.append("-" * 72)
    for reg, delta in sorted_deltas_neg:
        if delta >= 0:
            break
        name = reg_names.get(reg, f"REG_{reg}")
        sv = agg.get("reg_freq", {}).get(reg, 0)
        pv = par.get("reg_freq", {}).get(reg, 0)
        report.append(f"{reg:>6} {name:<40} {sv:>8} {pv:>8} {delta:>+8}")

    report.append("\n--- Processes in Parallel Trace ---")
    report.append(f"  PIDs:  {', '.join(str(p) for p in sorted(par.get('pids', set()))) or 'none'}")
    report.append(f"  Comms: {', '.join(sorted(par.get('comms', set()))) or 'none'}")

    s_jc = agg.get("job_commits", {"total": 0, "by_slot": {}})
    p_jc = par.get("job_commits", {"total": 0, "by_slot": {}})
    report.append("\n--- Job Commits: Sum-of-Singles vs Parallel ---")
    s_total = s_jc.get("total", 0)
    p_total = p_jc.get("total", 0)
    delta = p_total - s_total
    report.append(f"  Sum-of-singles total: {s_total}")
    report.append(f"  Parallel total:       {p_total}")
    report.append(f"  Delta:                {delta:+d}")
    if s_total > 0:
        ratio = p_total / s_total
        report.append(f"  Ratio (par/single):   {ratio:.2f}x")
        if ratio < 0.95:
            report.append("  → Parallel run committed FEWER jobs — buffer saturation"
                          " or scheduler starvation under contention.")
        elif ratio > 1.05:
            report.append("  → Parallel run committed MORE jobs — increased churn"
                          " (re-submission/soft-stop) under contention.")

    if csf:
        report.append("\n  Per-doorbell breakdown (top 8):")
        all_db = set(s_jc.get("by_slot", {}).keys()) | set(p_jc.get("by_slot", {}).keys())
        rows = []
        for db in all_db:
            sv = s_jc.get("by_slot", {}).get(db, 0)
            pv = p_jc.get("by_slot", {}).get(db, 0)
            rows.append((db, sv, pv, pv - sv))
        rows.sort(key=lambda r: -(r[1] + r[2]))
        report.append(f"    {'DB':>4} {'Singles':>10} {'Parallel':>10} {'Delta':>10}")
        for db, sv, pv, d in rows[:8]:
            report.append(f"    {db - 255:>4} {sv:>10} {pv:>10} {d:>+10}")
    else:
        report.append("\n  Per-job-slot breakdown:")
        all_slots = sorted(set(s_jc.get("by_slot", {}).keys()) |
                            set(p_jc.get("by_slot", {}).keys()))
        report.append(f"    {'Slot':>5} {'Singles':>10} {'Parallel':>10} {'Delta':>10}")
        for slot in all_slots:
            sv = s_jc.get("by_slot", {}).get(slot, 0)
            pv = p_jc.get("by_slot", {}).get(slot, 0)
            report.append(f"    JS{slot:<3} {sv:>10} {pv:>10} {pv - sv:>+10}")

    return "\n".join(report)




def _contention_detail(single_stats_list, par_stats, group_name, csf=False):
    """Extended contention detail: per-category ratios, new registers, top amplified."""
    agg = aggregate_single_stats(single_stats_list)
    par = par_stats

    lines = []
    lines.append(f"\n{'#'*80}")
    lines.append(f"# DETAILED CONTENTION ANALYSIS: {group_name}")
    lines.append(f"{'#'*80}")

    s_tot = agg['total']
    p_tot = par['total']
    delta = p_tot - s_tot
    pct   = (delta / s_tot * 100) if s_tot else float('inf')
    lines.append(f"\nTotal MMIO events:")
    lines.append(f"  Sum-of-singles : {s_tot:>10,}")
    lines.append(f"  Concurrent     : {p_tot:>10,}")
    lines.append(f"  Delta          : {delta:>+10,}  ({pct:>+.1f}%)")

    s_jc = agg.get('job_commits', {}).get('total', 0)
    p_jc = par.get('job_commits', {}).get('total', 0)
    lines.append(f"\nJob commits:")
    lines.append(f"  Sum-of-singles : {s_jc:>10,}")
    lines.append(f"  Concurrent     : {p_jc:>10,}")
    if s_jc:
        ratio = p_jc / s_jc
        lines.append(f"  Ratio          : {ratio:>10.3f}x  "
                     f"({'MORE' if ratio > 1.05 else 'FEWER' if ratio < 0.95 else 'SAME'} jobs under concurrency)")

    all_cats = set(agg.get('cat_freq', {}).keys()) | set(par.get('cat_freq', {}).keys())
    lines.append(f"\nPer-category event counts (contention overhead):")
    lines.append(f"  {'Category':<18} {'Singles':>10} {'Concurrent':>12} {'Delta':>10} {'Overhead':>10}")
    lines.append(f"  {'-'*62}")
    for cat in sorted(all_cats):
        sv = agg.get('cat_freq', {}).get(cat, 0)
        pv = par.get('cat_freq', {}).get(cat, 0)
        d  = pv - sv
        oh = (d / sv * 100) if sv else float('inf')
        oh_str = f"{oh:>+.1f}%" if sv else "NEW"
        lines.append(f"  {cat:<18} {sv:>10,} {pv:>12,} {d:>+10,} {oh_str:>10}")

    lines.append(f"\nR/W ratio shifts under concurrency:")
    lines.append(f"  {'Category':<18} {'Singles R/W':>12} {'Concurrent R/W':>15} {'Shift':>8}")
    lines.append(f"  {'-'*55}")
    for cat in sorted(all_cats):
        srw = agg.get('cat_rw', {}).get(cat, {'R': 0, 'W': 0})
        prw = par.get('cat_rw', {}).get(cat, {'R': 0, 'W': 0})
        sr = srw['R'] / max(srw['W'], 1)
        pr = prw['R'] / max(prw['W'], 1)
        lines.append(f"  {cat:<18} {sr:>12.3f} {pr:>15.3f} {pr-sr:>+8.3f}")

    single_regs = set(agg.get('reg_freq', {}).keys())
    par_regs    = set(par.get('reg_freq', {}).keys())
    par_only    = par_regs - single_regs
    single_only = single_regs - par_regs
    reg_names   = {**agg.get('reg_names', {}), **par.get('reg_names', {})}

    lines.append(f"\nRegisters NEW under concurrency (only in concurrent trace) [{len(par_only)}]:")
    if par_only:
        lines.append(f"  {'Enum':>5} {'Name':<40} {'Count':>8} {'Category'}")
        lines.append(f"  {'-'*65}")
        for reg in sorted(par_only):
            nm  = reg_names.get(reg, f"REG_{reg}")
            cnt = par['reg_freq'][reg]
            if reg <= 76 or reg >= 539:
                cat = "GPU_CONTROL"
            elif reg <= 390:
                cat = "JOB_CONTROL"
            else:
                cat = "MMU"
            lines.append(f"  {reg:>5} {nm:<40} {cnt:>8,} {cat}")
    else:
        lines.append("  (none — no new registers under concurrency)")

    lines.append(f"\nRegisters LOST under concurrency (only in single traces) [{len(single_only)}]:")
    if single_only:
        lines.append(f"  {'Enum':>5} {'Name':<40} {'Count':>8}")
        lines.append(f"  {'-'*55}")
        for reg in sorted(single_only):
            nm  = reg_names.get(reg, f"REG_{reg}")
            cnt = agg['reg_freq'][reg]
            lines.append(f"  {reg:>5} {nm:<40} {cnt:>8,}")
    else:
        lines.append("  (none — no registers disappear under concurrency)")

    deltas = {}
    for reg in single_regs | par_regs:
        sv = agg.get('reg_freq', {}).get(reg, 0)
        pv = par.get('reg_freq', {}).get(reg, 0)
        deltas[reg] = pv - sv

    top_amp = sorted(deltas.items(), key=lambda x: -x[1])[:25]
    lines.append(f"\nTop 25 registers by contention amplification:")
    lines.append(f"  {'Enum':>5} {'Name':<38} {'Singles':>9} {'Concurrent':>11} {'Delta':>9} {'Ratio':>7}")
    lines.append(f"  {'-'*82}")
    for reg, d in top_amp:
        if d <= 0:
            break
        nm = reg_names.get(reg, f"REG_{reg}")
        sv = agg.get('reg_freq', {}).get(reg, 0)
        pv = par.get('reg_freq', {}).get(reg, 0)
        ratio = (pv / sv) if sv else float('inf')
        ratio_str = f"{ratio:.2f}x" if ratio != float('inf') else "∞"
        lines.append(f"  {reg:>5} {nm:<38} {sv:>9,} {pv:>11,} {d:>+9,} {ratio_str:>7}")

    top_sup = sorted(deltas.items(), key=lambda x: x[1])[:15]
    lines.append(f"\nTop 15 registers suppressed under concurrency (starved):")
    lines.append(f"  {'Enum':>5} {'Name':<38} {'Singles':>9} {'Concurrent':>11} {'Delta':>9}")
    lines.append(f"  {'-'*75}")
    for reg, d in top_sup:
        if d >= 0:
            break
        nm = reg_names.get(reg, f"REG_{reg}")
        sv = agg.get('reg_freq', {}).get(reg, 0)
        pv = par.get('reg_freq', {}).get(reg, 0)
        lines.append(f"  {reg:>5} {nm:<38} {sv:>9,} {pv:>11,} {d:>+9,}")

    mmu_regs_par    = {r: c for r, c in par.get('reg_freq', {}).items() if 391 <= r <= 538}
    mmu_regs_single = {r: c for r, c in agg.get('reg_freq', {}).items() if 391 <= r <= 538}
    if mmu_regs_par or mmu_regs_single:
        lines.append(f"\nMMU address-space register breakdown (concurrency = more AS pressure):")
        as_counts_par    = defaultdict(int)
        as_counts_single = defaultdict(int)
        for r, c in mmu_regs_par.items():
            if r >= 392:
                as_n = (r - 392) // 9
                as_counts_par[as_n] += c
        for r, c in mmu_regs_single.items():
            if r >= 392:
                as_n = (r - 392) // 9
                as_counts_single[as_n] += c
        all_as = sorted(set(as_counts_par.keys()) | set(as_counts_single.keys()))
        lines.append(f"  {'AS':>4} {'Singles':>10} {'Concurrent':>12} {'Delta':>10}")
        lines.append(f"  {'-'*40}")
        for as_n in all_as:
            sv = as_counts_single.get(as_n, 0)
            pv = as_counts_par.get(as_n, 0)
            lines.append(f"  AS{as_n:<2} {sv:>10,} {pv:>12,} {pv-sv:>+10,}")

    return "\n".join(lines)



def _resolve_sequence_dir(results_dir):
    """Find the directory with single-workload traces.

    Layout 1 (legacy):  results_dir/*.trace
    Layout 2 (new):     results_dir/sequence/*.trace
    """
    seq = results_dir / "sequence"
    if seq.is_dir() and any(seq.glob("*.trace")):
        return seq
    return results_dir


def _resolve_idle_stats(results_dir, idle_name, csf):
    """Locate and parse the idle trace.

    Searches: results_dir, results_dir/sequence/, results_dir/parallel*/
    """
    candidates = [results_dir / idle_name,
                  results_dir / "sequence" / idle_name]
    candidates += [d / idle_name for d in sorted(results_dir.glob("parallel*"))]
    for path in candidates:
        if path.exists():
            print(f"Parsing idle trace: {path}")
            recs = parse_trace_file(str(path))
            return compute_stats(recs, "idle", csf=csf), path
    print(f"WARNING: No idle trace found in {results_dir}")
    return compute_stats([], "idle", csf=csf), None


def _build_cross_workload_summary(stats_list):
    """Build a compact cross-workload summary table."""
    lines = []
    lines.append("=" * 90)
    lines.append("Cross-Workload Summary (Sequential)")
    lines.append("=" * 90)
    lines.append(f"{'Workload':<20}{'Events':>10}{'Reads':>10}{'Writes':>10}"
                 f"{'UniqRegs':>10}{'Rate/s':>12}{'R/W':>8}{'Jobs':>10}")
    lines.append("-" * 90)
    for st in sorted(stats_list, key=lambda s: s['label']):
        jobs = st.get('job_commits', {}).get('total', 0)
        lines.append(f"{st['label']:<20}{st['total']:>10}{st['reads']:>10}"
                     f"{st['writes']:>10}{st['unique_regs']:>10}"
                     f"{st['rate_per_s']:>12.1f}{st['rw_ratio']:>8.2f}"
                     f"{jobs:>10}")

    tot_ev = sum(s['total'] for s in stats_list)
    tot_jobs = sum(s.get('job_commits', {}).get('total', 0) for s in stats_list)
    lines.append("-" * 90)
    lines.append(f"{'TOTAL':<20}{tot_ev:>10}{'':>30}{'':>10}{'':>12}{'':>8}{tot_jobs:>10}")
    return "\n".join(lines)


def _build_job_commit_table(stats_list, csf=False):
    """Standalone job-commit summary across all single workloads."""
    lines = []
    lines.append("=" * 78)
    lines.append("Job Commit Summary (Sequential Runs)")
    lines.append("=" * 78)
    if csf:
        lines.append("CSF GPU: counts unique DOORBELL writes (firmware work submissions)")
    else:
        lines.append("JM GPU: counts writes to JSn_COMMAND_NEXT == JS_COMMAND_START")
        lines.append("Submitter is typically a kworker — attribution is by trace file.")
    lines.append("")
    lines.append(f"{'Workload':<20} {'Total':>8} {'Slots':>8}  {'Per-slot breakdown'}")
    lines.append("-" * 78)
    for st in sorted(stats_list, key=lambda s: -s.get('job_commits', {}).get('total', 0)):
        jc = st.get('job_commits', {"total": 0, "by_slot": {}})
        slots = jc.get('by_slot', {})
        if not slots:
            slot_str = "(none)"
        elif csf:
            top = sorted(slots.items(), key=lambda x: -x[1])[:3]
            slot_str = ", ".join(f"DB{k - 255}={v}" for k, v in top)
        else:
            slot_str = ", ".join(f"JS{k}={v}" for k, v in sorted(slots.items()))
        lines.append(f"{st['label']:<20} {jc['total']:>8} {len(slots):>8}  {slot_str}")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description='Analyze Mali MMIO profiles')
    parser.add_argument('results_dir', help='Directory containing trace files'
                        ' (or a parent containing sequence/ and parallel-gX/)')
    parser.add_argument('--idle', default='idle.trace',
                        help='Idle trace filename (default: idle.trace)')
    parser.add_argument('--active', nargs='*',
                        help='Active trace filename(s) (default: all non-idle traces)')
    parser.add_argument('--parallel', action='store_true',
                        help='Compare single vs parallel workload traces')
    parser.add_argument('--parallel-dir',
                        help='Path to parallel traces directory (default: <results_dir>/parallel)')
    parser.add_argument('--concurrent-eval', action='store_true',
                        help='Analyze concurrent workload groups vs sum-of-singles')
    parser.add_argument('--concurrent-dir',
                        default='concurrent_evaluation/evaluation',
                        help='Path to concurrent group traces relative to results_dir'
                             ' (default: concurrent_evaluation/evaluation)')
    parser.add_argument('--sequence-dir', default=None,
                        help='Path to single-workload traces relative to results_dir'
                             ' (used with --concurrent-eval; default: auto-detected)')
    parser.add_argument('-o', '--output', help='Output report file')
    parser.add_argument('--csf', action='store_true',
                        help='Use CSF register map (Mali-G610+) instead of JM (Mali-G71)')
    parser.add_argument('--consolidated', action='store_true',
                        help='Write a single consolidated report covering '
                             'sequence + all parallel-gX runs.')
    args = parser.parse_args()

    set_regmap_mode(csf=args.csf)

    results_dir = Path(args.results_dir)
    if not results_dir.is_dir():
        print(f"Error: {results_dir} is not a directory", file=sys.stderr)
        sys.exit(1)

    if args.concurrent_eval:
        _run_concurrent_eval_analysis(results_dir, args)
        return

    idle_stats, idle_path = _resolve_idle_stats(results_dir, args.idle, args.csf)

    if args.parallel and not args.consolidated:
        _run_parallel_analysis(results_dir, idle_stats, args)
        return

    if args.consolidated:
        _run_consolidated_analysis(results_dir, idle_stats, args)
        return

    seq_dir = _resolve_sequence_dir(results_dir)

    if args.active:
        active_files = [seq_dir / f for f in args.active]
    else:
        active_files = [f for f in seq_dir.glob("*.trace")
                        if f.name != args.idle]

    if not active_files:
        print("No active trace files found.")
        report = compare_idle_active(idle_stats, compute_stats([], "active", csf=args.csf), csf=args.csf)
        print(report)
        return

    all_stats = []
    for active_path in sorted(active_files):
        print(f"\nParsing active trace: {active_path}")
        active_records = parse_trace_file(str(active_path))
        active_stats = compute_stats(active_records, active_path.stem, csf=args.csf)
        all_stats.append(active_stats)

        jobs_path = active_path.with_suffix(".jobs")
        kmod_jobs = read_jobs_file(jobs_path) if jobs_path.exists() else None

        report = compare_idle_active(idle_stats, active_stats, csf=args.csf,
                                      active_jobs_kmod=kmod_jobs)
        print(report)

        report_path = args.output or str(results_dir / f"report_{active_path.stem}.txt")
        with open(report_path, 'w') as f:
            f.write(report)
        print(f"\nReport saved to: {report_path}")

    if len(active_files) > 1:
        summary = _build_cross_workload_summary(all_stats)
        print("\n" + summary)
        jobs_table = _build_job_commit_table(all_stats, csf=args.csf)
        print("\n" + jobs_table)


def _run_parallel_analysis(results_dir, idle_stats, args):
    """Run single-vs-parallel comparison analysis."""
    if args.parallel_dir:
        parallel_dir = Path(args.parallel_dir)
    else:
        parallel_dir = results_dir / "parallel"
    parallel_trace = parallel_dir / "parallel_all.trace"

    par_name = parallel_dir.name
    suffix = "" if par_name == "parallel" else f"_{par_name}"

    if not parallel_trace.exists():
        print(f"Error: No parallel trace at {parallel_trace}", file=sys.stderr)
        print("Run profiler.sh with -P to capture parallel traces.", file=sys.stderr)
        sys.exit(1)

    print(f"Parsing parallel trace: {parallel_trace}")
    parallel_records = parse_trace_file(str(parallel_trace))
    parallel_stats = compute_stats(parallel_records, par_name, csf=args.csf)

    seq_dir = _resolve_sequence_dir(results_dir)
    single_files = [f for f in seq_dir.glob("*.trace") if f.name != args.idle]
    if not single_files:
        print("No single-workload trace files found.")
        sys.exit(1)

    single_stats_list = []
    for sf in sorted(single_files):
        print(f"Parsing single trace: {sf}")
        recs = parse_trace_file(str(sf))
        single_stats_list.append(compute_stats(recs, sf.stem, csf=args.csf))

    report = compare_single_vs_parallel(single_stats_list, parallel_stats, csf=args.csf)
    print(report)

    report_path = args.output or str(results_dir / f"report_parallel{suffix}.txt")
    with open(report_path, 'w') as f:
        f.write(report)
    print(f"\nReport saved to: {report_path}")

    report2 = compare_idle_active(idle_stats, parallel_stats, csf=args.csf)
    report2_path = str(results_dir / f"report_idle_vs_parallel{suffix}.txt")
    with open(report2_path, 'w') as f:
        f.write(report2)
    print(f"Idle vs Parallel report saved to: {report2_path}")


def _run_consolidated_analysis(results_dir, idle_stats, args):
    """Generate ONE big report covering: idle, sequence runs, all parallel-gX."""
    seq_dir = _resolve_sequence_dir(results_dir)
    sequence_files = sorted(f for f in seq_dir.glob("*.trace")
                             if f.name != args.idle)

    print(f"Sequence directory: {seq_dir}")
    print(f"Found {len(sequence_files)} sequential workload traces")

    seq_stats = []
    for sf in sequence_files:
        print(f"  Parsing {sf.name}...")
        recs = parse_trace_file(str(sf))
        seq_stats.append(compute_stats(recs, sf.stem, csf=args.csf))

    parallel_runs = []
    for pdir in sorted(results_dir.glob("parallel*")):
        if not pdir.is_dir():
            continue
        ptrace = pdir / "parallel" / "parallel_all.trace"
        if not ptrace.exists():
            ptrace = pdir / "parallel_all.trace"
        if not ptrace.exists():
            continue
        print(f"Parsing parallel trace: {ptrace}")
        precs = parse_trace_file(str(ptrace))
        pstats = compute_stats(precs, pdir.name, csf=args.csf)
        gsize = None
        if "-g" in pdir.name:
            try:
                gsize = int(pdir.name.split("-g")[-1])
            except ValueError:
                pass
        parallel_runs.append({
            "name": pdir.name,
            "stats": pstats,
            "trace_path": ptrace,
            "group_size": gsize,
            "saturated": pstats['total'] >= 4194304,
        })

    out = []
    out.append("#" * 90)
    out.append("# PaDEx Mali GPU MMIO — CONSOLIDATED REGISTER ANALYSIS")
    out.append("#" * 90)
    out.append(f"# Results root:        {results_dir}")
    out.append(f"# Sequence directory:  {seq_dir}")
    out.append(f"# Parallel runs:       {len(parallel_runs)}"
               f" ({', '.join(p['name'] for p in parallel_runs) or 'none'})")
    out.append(f"# GPU mode:            {'CSF' if args.csf else 'JM'}")
    out.append(f"# Idle trace:          {idle_stats['total']} events,"
               f" {idle_stats['unique_regs']} unique regs,"
               f" {idle_stats['rate_per_s']:.1f} ev/s")
    out.append(f"# Sequence workloads:  {len(seq_stats)}")
    out.append("#" * 90)

    out.append("\n\n" + "#" * 90)
    out.append("# 1. CROSS-WORKLOAD SUMMARY")
    out.append("#" * 90 + "\n")
    out.append(_build_cross_workload_summary(seq_stats))

    out.append("\n\n" + "#" * 90)
    out.append("# 2. JOB COMMIT ANALYSIS (Sequential)")
    out.append("#" * 90 + "\n")
    out.append(_build_job_commit_table(seq_stats, csf=args.csf))

    out.append("\n\n" + "#" * 90)
    out.append("# 3. PER-WORKLOAD IDLE vs ACTIVE COMPARISONS")
    out.append("#" * 90 + "\n")
    for st, sf in zip(seq_stats, sequence_files):
        jobs_path = sf.with_suffix(".jobs")
        kmod_jobs = read_jobs_file(jobs_path) if jobs_path.exists() else None
        out.append(compare_idle_active(idle_stats, st, csf=args.csf,
                                        active_jobs_kmod=kmod_jobs))
        out.append("")

    if parallel_runs:
        out.append("\n\n" + "#" * 90)
        out.append("# 4. PARALLEL CONTENTION ANALYSIS")
        out.append("#" * 90 + "\n")

        out.append("--- Parallel run summary ---")
        out.append(f"{'Run':<15} {'GroupSize':>10} {'Events':>12} {'UniqRegs':>10}"
                   f" {'Jobs':>10} {'Saturated':>12}")
        out.append("-" * 80)
        for p in parallel_runs:
            ps = p['stats']
            jobs = ps.get('job_commits', {}).get('total', 0)
            sat = "YES (cap)" if p['saturated'] else "no"
            gs = p['group_size'] if p['group_size'] is not None else "?"
            out.append(f"{p['name']:<15} {str(gs):>10} {ps['total']:>12}"
                       f" {ps['unique_regs']:>10} {jobs:>10} {sat:>12}")
        out.append("\nNOTE: 'Saturated' means the trace hit the kmod ring-buffer cap of"
                   " 4,194,304 events.\n      In that case the trace contains only the"
                   " MOST RECENT 4M events of the run,\n      so absolute counts are"
                   " a lower bound, but per-register *ratios* remain meaningful.\n")

        for p in parallel_runs:
            out.append("\n" + "=" * 80)
            out.append(f"### {p['name']} (group size: {p['group_size']}) ###")
            out.append("=" * 80)
            out.append(compare_single_vs_parallel(seq_stats, p['stats'], csf=args.csf))

        out.append("\n\n" + "#" * 90)
        out.append("# 5. IDLE vs PARALLEL")
        out.append("#" * 90 + "\n")
        for p in parallel_runs:
            out.append(compare_idle_active(idle_stats, p['stats'], csf=args.csf))
            out.append("")

    if len(parallel_runs) >= 2:
        out.append("\n" + "#" * 90)
        out.append("# 6. PARALLEL SCALING TABLE")
        out.append("#" * 90 + "\n")
        sum_seq_jobs = sum(s.get('job_commits', {}).get('total', 0) for s in seq_stats)
        sum_seq_events = sum(s['total'] for s in seq_stats)
        out.append(f"Baseline (sum of sequential runs):"
                   f" {sum_seq_events} events, {sum_seq_jobs} jobs")
        out.append("")
        out.append(f"{'Run':<15} {'Group':>7} {'Events':>12} {'vs.Seq':>10}"
                   f" {'Jobs':>10} {'vs.Seq':>10} {'UniqRegs':>10}")
        out.append("-" * 80)
        for p in parallel_runs:
            ps = p['stats']
            jobs = ps.get('job_commits', {}).get('total', 0)
            ev_ratio = (ps['total'] / sum_seq_events) if sum_seq_events else 0
            jb_ratio = (jobs / sum_seq_jobs) if sum_seq_jobs else 0
            gs = p['group_size'] if p['group_size'] is not None else "?"
            out.append(f"{p['name']:<15} {str(gs):>7} {ps['total']:>12}"
                       f" {ev_ratio:>9.2f}x {jobs:>10} {jb_ratio:>9.2f}x"
                       f" {ps['unique_regs']:>10}")

    report_text = "\n".join(out)

    out_path = args.output or str(results_dir / "report_consolidated.txt")
    with open(out_path, 'w') as f:
        f.write(report_text)
    print(f"\nConsolidated report written to: {out_path}")
    print(f"Total length: {len(report_text)} bytes,"
          f" {report_text.count(chr(10))} lines")


def _run_concurrent_eval_analysis(results_dir, args):
    """Analyze concurrent workload groups vs sum-of-constituent singles."""
    if args.sequence_dir:
        sequence_dir = results_dir / args.sequence_dir
    else:
        sequence_dir = _resolve_sequence_dir(results_dir)
    concurrent_dir = results_dir / args.concurrent_dir

    if not concurrent_dir.is_dir():
        print(f"Error: {concurrent_dir} is not a directory", file=sys.stderr)
        sys.exit(1)
    if not sequence_dir.is_dir():
        print(f"Error: {sequence_dir} is not a directory", file=sys.stderr)
        sys.exit(1)

    out = []
    out.append("#" * 80)
    out.append("# PaDEx Mali-G71 CONCURRENT EVALUATION — ADDITIONAL REGISTER ANALYSIS")
    out.append("#" * 80)
    out.append(f"# Concurrent traces: {concurrent_dir}")
    out.append(f"# Sequential traces: {sequence_dir}")
    out.append(f"# GPU mode: {'CSF' if args.csf else 'JM (Mali-G71)'}")
    out.append("#")
    out.append("# Method: for each concurrent group (2 workloads running simultaneously),")
    out.append("# compute sum-of-singles from the sequential traces for the same workloads,")
    out.append("# then diff against the concurrent trace to isolate contention overhead.")
    out.append("#" * 80)

    single_cache = {}
    needed = set(w for _, members in CONCURRENT_GROUPS for w in members)
    for wl in sorted(needed):
        trace_path = sequence_dir / f"{wl}.trace"
        if not trace_path.exists():
            print(f"WARNING: missing single trace for {wl}: {trace_path}", file=sys.stderr)
            single_cache[wl] = compute_stats([], wl, csf=args.csf)
            continue
        print(f"Loading single trace: {trace_path.name}")
        recs = parse_trace_file(str(trace_path))
        single_cache[wl] = compute_stats(recs, wl, csf=args.csf)

    out.append("\n\n" + "=" * 80)
    out.append("SUMMARY: Concurrent vs Sum-of-Singles Event Counts")
    out.append("=" * 80)
    out.append(f"  {'Group':<30} {'Singles':>10} {'Concurrent':>12} {'Delta':>10} {'Overhead':>10} {'Jobs(S)':>9} {'Jobs(C)':>9}")
    out.append(f"  {'-'*92}")

    group_results = []
    for group_name, members in CONCURRENT_GROUPS:
        trace_path = concurrent_dir / f"{group_name}.trace"
        if not trace_path.exists():
            print(f"WARNING: missing concurrent trace {trace_path}", file=sys.stderr)
            continue
        print(f"\nLoading concurrent trace: {trace_path.name}")
        crecs = parse_trace_file(str(trace_path))
        cstats = compute_stats(crecs, group_name, csf=args.csf)

        member_stats = [single_cache[w] for w in members]
        agg = aggregate_single_stats(member_stats)

        s_tot  = agg['total']
        c_tot  = cstats['total']
        delta  = c_tot - s_tot
        oh     = (delta / s_tot * 100) if s_tot else float('inf')
        s_jobs = agg.get('job_commits', {}).get('total', 0)
        c_jobs = cstats.get('job_commits', {}).get('total', 0)

        out.append(f"  {group_name:<30} {s_tot:>10,} {c_tot:>12,} {delta:>+10,} "
                   f"  {oh:>+7.1f}% {s_jobs:>9,} {c_jobs:>9,}")
        group_results.append((group_name, members, member_stats, cstats))

    out.append("\n\n" + "#" * 80)
    out.append("# STANDARD compare_single_vs_parallel REPORTS (per group)")
    out.append("#" * 80)
    for group_name, members, member_stats, cstats in group_results:
        out.append(f"\n\n{'='*80}")
        out.append(f"Group: {group_name}  (members: {', '.join(members)})")
        out.append(f"{'='*80}")
        out.append(compare_single_vs_parallel(member_stats, cstats, csf=args.csf))

    out.append("\n\n" + "#" * 80)
    out.append("# EXTENDED CONTENTION DETAIL (per group)")
    out.append("#" * 80)
    for group_name, members, member_stats, cstats in group_results:
        out.append(_contention_detail(member_stats, cstats, group_name, csf=args.csf))

    out.append("\n\n" + "#" * 80)
    out.append("# CROSS-GROUP: REGISTERS WITH CONSISTENT CONTENTION OVERHEAD")
    out.append("#" * 80)
    out.append("# Registers where concurrent count > single count in ALL 5 groups")
    out.append("#")

    all_regs = set()
    group_deltas = {}
    for group_name, members, member_stats, cstats in group_results:
        agg = aggregate_single_stats(member_stats)
        d = {}
        for reg in set(agg.get('reg_freq', {}).keys()) | set(cstats.get('reg_freq', {}).keys()):
            sv = agg.get('reg_freq', {}).get(reg, 0)
            pv = cstats.get('reg_freq', {}).get(reg, 0)
            d[reg] = pv - sv
            all_regs.add(reg)
        group_deltas[group_name] = d

    reg_names_all = {}
    for _, _, ms, cs in group_results:
        reg_names_all.update(aggregate_single_stats(ms).get('reg_names', {}))
        reg_names_all.update(cs.get('reg_names', {}))

    always_amplified = []
    always_suppressed = []
    mixed = []
    for reg in sorted(all_regs):
        dvals = [group_deltas[gn].get(reg, 0) for gn, _, _, _ in group_results]
        if all(d > 0 for d in dvals):
            always_amplified.append((reg, dvals))
        elif all(d < 0 for d in dvals):
            always_suppressed.append((reg, dvals))
        elif any(d != 0 for d in dvals):
            mixed.append((reg, dvals))

    gnames_short = [gn.split("_", 1)[0] for gn, _, _, _ in group_results]
    hdr = f"  {'Enum':>5} {'Name':<38} " + " ".join(f"{g:>8}" for g in gnames_short)

    out.append(f"\nRegisters ALWAYS amplified under concurrency [{len(always_amplified)}]:")
    out.append(hdr)
    out.append(f"  {'-'*85}")
    for reg, dvals in sorted(always_amplified, key=lambda x: -max(x[1])):
        nm = reg_names_all.get(reg, f"REG_{reg}")
        dstrs = " ".join(f"{d:>+8,}" for d in dvals)
        out.append(f"  {reg:>5} {nm:<38} {dstrs}")

    out.append(f"\nRegisters ALWAYS suppressed under concurrency [{len(always_suppressed)}]:")
    out.append(hdr)
    out.append(f"  {'-'*85}")
    for reg, dvals in sorted(always_suppressed, key=lambda x: min(x[1])):
        nm = reg_names_all.get(reg, f"REG_{reg}")
        dstrs = " ".join(f"{d:>+8,}" for d in dvals)
        out.append(f"  {reg:>5} {nm:<38} {dstrs}")

    out.append(f"\nRegisters with mixed behavior (amplified in some, suppressed in others) [{len(mixed)}]:")
    out.append(hdr)
    out.append(f"  {'-'*85}")
    for reg, dvals in sorted(mixed, key=lambda x: -max(abs(d) for d in x[1])):
        nm = reg_names_all.get(reg, f"REG_{reg}")
        dstrs = " ".join(f"{d:>+8,}" for d in dvals)
        out.append(f"  {reg:>5} {nm:<38} {dstrs}")

    report = "\n".join(out)

    out_path = args.output or str(results_dir / "concurrent_evaluation" / "report_concurrent_eval.txt")
    with open(out_path, 'w') as f:
        f.write(report)
    print(f"\nReport written to: {out_path}")
    print(f"Lines: {report.count(chr(10))}, Bytes: {len(report)}")


if __name__ == '__main__':
    main()
