# Apple M5 experiment, 2026-12-02

MacBook Air, Apple M5, macOS 27.2.1, Homebrew Clang 23.1.6. The performance cluster reports 128 KiB L1D per core and 16 MiB shared L2. Each bucket holds four 32-bit keys and four 32-bit values. The table is 85% full. The timed thread requests high QoS. macOS can migrate it.

The source and raw data are preserved from the December 2 experiment. Build the frozen harness on macOS AArch64 from the repository root with a standard library that provides `std::jthread`. A host equivalent to the original measurement is needed for a timing comparison.

```sh
CXX=clang++ cmake --preset release
cmake --build --preset release --target cuckoo-m5-20261202

BIN=./build/release/cuckoo-m5-20261202
"$BIN" --pilot --seed 20261201 --rounds 5 > build/pilot-new.csv
"$BIN" --seed 20261202 --distance 32 --rounds 9 > build/results-new.csv
"$BIN" --seed 20261202 --distance 32 --rounds 9 > build/repeat-main-new.csv
"$BIN" --kib 262144 --seed 20261203 --distance 32 --rounds 7 > build/repeat-256m-new.csv
"$BIN" --kib 524288 --seed 20261203 --distance 32 --rounds 7 > build/repeat-512m-new.csv
"$BIN" --scaling --seed 20261203 --distance 32 --rounds 9 > build/scaling-new.csv
```

The original harness emits its own CSV schema. For example, to recompute the main results for 50% batch hits and for the dependent chain:

```sh
python3 - <<'PY'
import csv
import statistics
from collections import defaultdict

samples = defaultdict(list)
with open("results/apple-m5-2026-12-02/results.csv", newline="") as source:
    for row in csv.DictReader(source):
        if row["mode"] == "dependent" or row["hits_pct"] == "50":
            key = (int(row["table_bytes"]), row["mode"], row["variant"])
            samples[key].append(int(row["elapsed_ns"]) / int(row["lookups"]))
for key, timings in sorted(samples.items()):
    print(*key, f"{statistics.median(timings):.3f} ns/lookup", f"n={len(timings)}")
PY
```

`pilot.csv` sweeps prefetch lookahead at 256 MiB with a separate seed. `results.csv` and `repeat-main.csv` use the original seed, four table sizes, and 0%, 50% and 100% batch hits. The two large-table repeats use a second seed. `scaling.csv` records aggregate throughput for 1, 2, 4, and 8 worker threads at 512 MiB. No performance counters for cache misses or DRAM traffic were collected.
