#!/usr/bin/env python3
"""Compare complete PSPRISM 3DS frame windows from the same gameplay route."""

import argparse
import json
import math
from pathlib import Path


def summarize(path, after, end):
    frames = renders = passes = 0
    elapsed = longest = 0.0
    slowest = float('inf')
    cursor = after
    with path.open(errors='replace') as log:
        for line in log:
            if not line.startswith('[psprism:frames] '):
                continue
            row = dict(item.split('=', 1) for item in line.split()[1:])
            frame = int(row['frame'])
            if frame <= after or frame > end:
                continue
            count = int(row['frames'])
            duration = float(row['span_ms'])
            maximum = float(row['max_ms'])
            complete = int(row['renders'])
            submitted = int(row['passes'])
            if (frame != cursor + count or count <= 0 or
                    not math.isfinite(duration) or duration <= 0 or
                    not math.isfinite(maximum) or maximum < 0 or
                    complete < 0 or submitted < 0):
                raise ValueError(f'{path} has an incomplete window near frame {frame}')
            frames += count
            renders += complete
            passes += submitted
            elapsed += duration
            longest = max(longest, maximum)
            slowest = min(slowest, 1000 * count / duration)
            cursor = frame

    if cursor != end or not frames:
        raise ValueError(f'{path} needs complete windows from {after + 1} through {end}')
    return dict(frames=frames, renders=renders, passes=passes,
                seconds=round(elapsed / 1000, 5), max_ms=longest,
                guest_fps=round(1000 * frames / elapsed, 3),
                render_fps=round(1000 * renders / elapsed, 3),
                min_window_fps=round(slowest, 3))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', type=Path, nargs='+')
    parser.add_argument('--after', type=int, required=True, help='last warmup frame')
    parser.add_argument('--end', type=int, required=True, help='last measured frame')
    args = parser.parse_args()
    try:
        results = {str(p): summarize(p, args.after, args.end) for p in args.logs}
    except (OSError, KeyError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(results, indent=2))


if __name__ == '__main__':
    main()
