#!/usr/bin/env python3
"""
PaDEx MMIO Trace Parser

Parses debugfs output from the mmio_tracer kernel module into structured
CSV/JSON for analysis.

Debugfs trace format (from /sys/kernel/debug/mali_mmio/trace):
  <timestamp_ns> <pid> <comm> <R|W> <width> <reg_enum> <0xvalue> <caller>

Usage:
    python3 parse_trace.py <trace_file> [-o output.csv] [-f json]
"""

import re
import csv
import json
import sys
import argparse
from pathlib import Path

TRACE_RE = re.compile(
    r'^(?P<timestamp_ns>\d+)\s+'
    r'(?P<pid>\d+)\s+'
    r'(?P<comm>\S+)\s+'
    r'(?P<dir>[RW])\s+'
    r'(?P<width>\d+)\s+'
    r'(?P<reg_enum>\d+)\s+'
    r'(?P<value>0x[0-9a-fA-F]+)\s+'
    r'(?P<caller>\S+)'
)


_REG_ENUM_NAMES_JM = None
_REG_ENUM_NAMES_CSF = None

def _load_jm_map():
    global _REG_ENUM_NAMES_JM
    if _REG_ENUM_NAMES_JM is not None:
        return _REG_ENUM_NAMES_JM
    try:
        from reg_enum_map import REG_ENUM_NAMES as jm_map
        _REG_ENUM_NAMES_JM = jm_map
    except ImportError:
        _REG_ENUM_NAMES_JM = {
            0: "GPU_ID", 7: "GPU_IRQ_RAWSTAT", 11: "GPU_COMMAND",
            77: "JOB_IRQ_RAWSTAT", 391: "MMU_IRQ_RAWSTAT",
        }
    return _REG_ENUM_NAMES_JM

def _load_csf_map():
    global _REG_ENUM_NAMES_CSF
    if _REG_ENUM_NAMES_CSF is not None:
        return _REG_ENUM_NAMES_CSF
    try:
        from reg_enum_map_csf import REG_ENUM_NAMES as csf_map
        _REG_ENUM_NAMES_CSF = csf_map
    except ImportError:
        _REG_ENUM_NAMES_CSF = {
            0: "GPU_CONTROL__GPU_ID", 6: "GPU_CONTROL__CSF_ID",
            51: "GPU_CONTROL__MCU_CONTROL", 52: "GPU_CONTROL__MCU_STATUS",
            63: "JOB_CONTROL__JOB_IRQ_RAWSTAT", 67: "MMU_CONTROL__IRQ_RAWSTAT",
        }
    return _REG_ENUM_NAMES_CSF

_use_csf = False

def set_regmap_mode(csf=False):
    """Select JM or CSF register map for parsing."""
    global _use_csf
    _use_csf = csf

def get_reg_enum_names():
    """Return the active register enum name mapping."""
    if _use_csf:
        return _load_csf_map()
    return _load_jm_map()

REG_ENUM_NAMES = property(lambda self: get_reg_enum_names())


def categorize_reg(reg_enum):
    """Categorize register by its enum value.

    Dispatches to JM or CSF layout based on the active regmap mode.
    """
    if _use_csf:
        return _categorize_reg_csf(reg_enum)
    return _categorize_reg_jm(reg_enum)


def _categorize_reg_jm(reg_enum):
    """JM layout from mali_kbase_regmap_jm_enums.h:
      GPU_CONTROL: 0-76, 539-544
      JOB_CONTROL: 77-390
      MMU:         391-538
    """
    if reg_enum <= 76:
        return "GPU_CONTROL"
    elif reg_enum <= 390:
        return "JOB_CONTROL"
    elif reg_enum <= 538:
        return "MMU"
    elif reg_enum <= 544:
        return "GPU_CONTROL"
    return "UNKNOWN"


def _categorize_reg_csf(reg_enum):
    """CSF layout from mali_kbase_regmap_csf_enums.h:
      GPU_CONTROL:  0-62, 319+
      JOB_CONTROL:  63-66
      MMU_CONTROL:  67-214
      USER:         215
      IPA_CONTROL:  216-254
      DOORBELL:     255-318
    """
    if reg_enum <= 62:
        return "GPU_CONTROL"
    elif reg_enum <= 66:
        return "JOB_CONTROL"
    elif reg_enum <= 214:
        return "MMU_CONTROL"
    elif reg_enum == 215:
        return "USER"
    elif reg_enum <= 254:
        return "IPA_CONTROL"
    elif reg_enum <= 318:
        return "DOORBELL"
    elif reg_enum <= 343:
        return "GPU_CONTROL"
    return "UNKNOWN"


def parse_trace_file(filepath):
    """Parse a trace file and yield structured records."""
    reg_names = get_reg_enum_names()
    records = []
    with open(filepath, 'r') as f:
        for line_no, line in enumerate(f, 1):
            m = TRACE_RE.match(line.strip())
            if not m:
                continue

            reg_enum = int(m.group('reg_enum'))
            rec = {
                'ftrace_ts': int(m.group('timestamp_ns')) / 1e9,
                'timestamp_ns': int(m.group('timestamp_ns')),
                'pid': int(m.group('pid')),
                'comm': m.group('comm'),
                'direction': m.group('dir'),
                'width': int(m.group('width')),
                'reg_enum': reg_enum,
                'reg_name': reg_names.get(reg_enum, f"REG_{reg_enum}"),
                'reg_category': categorize_reg(reg_enum),
                'value': int(m.group('value'), 16),
                'caller': m.group('caller'),
            }
            records.append(rec)

    return records


def write_csv(records, output_path):
    """Write records to CSV."""
    if not records:
        print("No records to write.", file=sys.stderr)
        return

    fieldnames = list(records[0].keys())
    with open(output_path, 'w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=fieldnames)
        writer.writeheader()
        for rec in records:
            writer.writerow(rec)


def write_json(records, output_path):
    """Write records to JSON."""
    with open(output_path, 'w') as f:
        json.dump(records, f, indent=2)


def main():
    parser = argparse.ArgumentParser(description='Parse Mali MMIO trace files')
    parser.add_argument('trace_file', help='Input trace file')
    parser.add_argument('-o', '--output', help='Output file path')
    parser.add_argument('-f', '--format', choices=['csv', 'json'], default='csv',
                        help='Output format (default: csv)')
    parser.add_argument('--csf', action='store_true',
                        help='Use CSF register map (Mali-G610+) instead of JM (Mali-G71)')
    args = parser.parse_args()

    set_regmap_mode(csf=args.csf)

    trace_path = Path(args.trace_file)
    if not trace_path.exists():
        print(f"Error: {trace_path} not found", file=sys.stderr)
        sys.exit(1)

    records = parse_trace_file(str(trace_path))
    print(f"Parsed {len(records)} MMIO events from {trace_path.name}")

    if args.output:
        out_path = args.output
    else:
        suffix = '.csv' if args.format == 'csv' else '.json'
        out_path = str(trace_path.with_suffix(suffix))

    if args.format == 'csv':
        write_csv(records, out_path)
    else:
        write_json(records, out_path)

    print(f"Output written to {out_path}")
    return records


if __name__ == '__main__':
    main()
