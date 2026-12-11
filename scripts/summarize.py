#!/usr/bin/env python3
"""Summarize benchmark CSVs without pooling different workload configurations."""

import argparse
import csv
import statistics
import sys
from collections import defaultdict
from pathlib import Path

PARAMETERS = (
    "seed", "table_bytes", "keys", "load_pct", "mode", "hits_pct", "distribution",
    "threads", "variant", "prefetch_distance", "lookups",
)


def summarize(paths):
    for path in paths:
        with path.open(newline="") as source:
            reader = csv.DictReader(source)
            required = {*PARAMETERS, "elapsed_ns", "round"}
            if not required.issubset(reader.fieldnames or ()):
                raise ValueError(f"{path}: expected CSV from cuckoo-bench")
            groups = defaultdict(dict)
            for row in reader:
                workload = tuple(row[key] for key in PARAMETERS)
                round_id = int(row["round"])
                elapsed = int(row["elapsed_ns"])
                lookups = int(row["lookups"])
                if round_id < 0 or elapsed < 0 or lookups <= 0 or round_id in groups[workload]:
                    raise ValueError(f"{path}:{reader.line_num}: invalid sample or repeated round")
                groups[workload][round_id] = elapsed / lookups
        if not groups:
            raise ValueError(f"{path}: no measured rounds")
        for workload, samples in sorted(groups.items()):
            data = list(samples.values())
            center = statistics.median(data)
            mad = statistics.median(abs(point - center) for point in data)
            yield (
                str(path), *workload, len(data), f"{center:.6f}", f"{mad:.6f}",
                f"{min(data):.6f}", f"{max(data):.6f}",
            )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", nargs="+", type=Path)
    args = parser.parse_args()
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("source", *PARAMETERS, "samples", "median_ns", "mad_ns", "min_ns", "max_ns"))
    try:
        writer.writerows(summarize(args.csv))
    except (OSError, ValueError, TypeError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
