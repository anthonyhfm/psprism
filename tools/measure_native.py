#!/usr/bin/env python3
"""Measure Refract frame submission intervals in one or more simultaneous runs."""

import argparse
import json
import math
import re
import statistics
from pathlib import Path


def read_trace(path, after):
    frames = []
    with path.open('rb') as trace:
        for line in trace:
            if after:
                if after in line:
                    after = None
                continue
            match = re.search(rb'\[psprism:present\] (\d+)', line)
            if match:
                frames.append(int(match[1]))
    if len(frames) < 2:
        raise ValueError(f'{path} has too few frames')
    return frames


def summarize(frames, start, end):
    selected = [t for t in frames if start <= t <= end]
    intervals = [(b - a) / 1000 for a, b in zip(selected, selected[1:])]
    if not intervals or min(intervals) < 0:
        raise ValueError('Need overlapping traces with monotonic timestamps')
    return dict(frames=len(selected), seconds=(selected[-1] - selected[0]) / 1e6,
                median_ms=statistics.median(intervals),
                p95_ms=sorted(intervals)[math.ceil(len(intervals) * .95) - 1],
                max_ms=max(intervals))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', type=Path, nargs='+')
    parser.add_argument('--after', default='', help='start after this log marker')
    parser.add_argument('--skip', type=float, default=0, help='warmup seconds')
    parser.add_argument('--seconds', type=float, help='limit the sample duration')
    args = parser.parse_args()
    traces = {str(p): read_trace(p, args.after.encode()) for p in args.logs}
    start = max(t[0] for t in traces.values()) + args.skip * 1e6
    end = min(t[-1] for t in traces.values())
    if args.seconds is not None:
        if end - start < args.seconds * 1e6:
            parser.error('insufficient common sample duration')
        end = start + args.seconds * 1e6
    print(json.dumps({p: summarize(t, start, end) for p, t in traces.items()}, indent=2))


if __name__ == '__main__':
    main()
