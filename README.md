# Cuckoo Probe Bench

This microbenchmark measures what SIMD, software prefetch, and independent addresses each contribute to lookup performance. Every probe kernel uses the same read-only two-choice Cuckoo table. A bucket holds four 32-bit keys followed by four 32-bit values, so the scalar, AArch64 NEON, and x86-64 SSE2 kernels share the same 32-byte layout.

## Cross-platform measurements from 2026-12-11

The same single-threaded lookup benchmark ran on seven CPUs, including Apple M5,
TaiShan-v110, Ryzen 5 5600H, and four Xeons. At 256 MiB and 50% batch hits, software
prefetch improved unrolled scalar throughput by 2.03–3.47×. With identical prefetch
lookahead, SIMD throughput ranged from 0.96× to 1.21× that of unrolled scalar.
Serializing the second bucket address raised dependent lookup latency by 1.58–1.79×.

[Experiment notes and reproduction](results/cross-platform-2026-12-11/) ·
[Per-seed medians](results/cross-platform-2026-12-11/medians.csv) ·
[Typst source](results/cross-platform-2026-12-11/figures/benchmarks.typ) ·
[Render instructions](results/cross-platform-2026-12-11/#render-the-readme-figures)

![Across seven CPUs, SIMD reaches 1.43–2.54× unrolled scalar throughput at 32 KiB. At 256 MiB it reaches 1.33–2.81× without prefetch and 0.96–1.21× with matched prefetch.](results/cross-platform-2026-12-11/figures/simd-throughput.png)

![At 256 MiB, software prefetch raises unrolled scalar throughput by 2.03–3.47× across seeds and raises SIMD throughput by 1.21–1.94×.](results/cross-platform-2026-12-11/figures/software-prefetch.png)

![For 256 MiB dependent chains, waiting for the first bucket before computing the second bucket address raises latency to 1.58–1.79× the independent-address control.](results/cross-platform-2026-12-11/figures/address-dependency.png)

## Build and run

Use CMake 3.24+, a C++20 toolchain with `std::barrier`, and Python 3.9+ for tests and analysis. The CI matrix covers macOS AArch64 and Linux on AArch64 and x86-64. The executable needs only the standard and system libraries. Configure with `-DBUILD_TESTING=OFF` to build without Python.

```sh
cmake --preset release
cmake --build --preset release --parallel
ctest --preset release

./build/release/cuckoo-bench --list-variants
./build/release/cuckoo-bench --kib 256 --load 90 --hits 73 \
  --distribution hotspot --rounds 9 > build/hotspot.csv
python3 scripts/summarize.py build/hotspot.csv

./build/release/cuckoo-bench --kib 262144 --mode dependent \
  --variant parallel2 --variant serial2 --rounds 9 > build/dependent.csv
```

Use the `native` preset for host-tuned builds and `sanitize` for ASan/UBSan. Record the compiler, CPU, and flags when comparing machines. Kernel translation units disable loop and SLP auto-vectorization. The explicit SIMD intrinsics still compile to SIMD instructions. Use `llvm-objdump --disassemble --demangle build/release/cuckoo-bench` to inspect how the selected compiler lowers the kernels.

## Workloads

| Parameter | Available measurements |
| --- | --- |
| Table size and load | Power-of-two sizes from 1 KiB to 512 MiB, requested occupancy 1–95%. Placement retries up to eight salts before reporting a construction failure. |
| Batch queries | Independent keys, 0–100% hits, one or more worker threads, configurable prefetch lookahead. |
| Key distribution | Uniform hits and random misses. Hotspot draws 90% of hits from a fixed 1% subset of resident keys. Bucket-local sorts the same uniform stream by primary bucket. |
| Dependent latency | One hit-only chain whose next key comes from the previous value. The matched scalar control pair touches identical buckets, with the second address either ready from the key or waiting for the first load. |
| Variants | Early-exit scalar, looped and unrolled scalar, scalar index and SWAR masks, SIMD masking and index extraction, prefetch pairs, and the matched dependency controls. |

Two probe modes answer different questions. Batch time divided by lookup count measures reciprocal throughput. Dependent time divided by lookup count measures the cost along a serial chain. For a threaded batch, the reported time covers the entire partitioned stream, including barrier synchronization. Threads are created outside the timed interval. Table construction, query generation, and checksum checking are also outside the timed interval. Each case discards a warmup round and shuffles variant order each round.

Run the larger profile to vary cache footprint, hit rate, load, locality, prefetch distance, and thread count. The scripts retain one CSV per configuration and a command manifest. The summary reports the median, median absolute deviation, and range for each variant and workload.

```sh
python3 scripts/run_matrix.py build/release/cuckoo-bench build/research \
  --profile research --rounds 7 --seed 20261202 --seed 20261203
python3 scripts/summarize.py build/research/*.csv > build/research-summary.csv
```

## Apple M5 results from 2026-12-02

The archived run used one Apple M5, 85% occupancy, and nine measured rounds. The batch workload used 50% hits. The dependency control used 100% hits. Times below are medians in ns/lookup.

| Batch table size | Scalar, unrolled | NEON | Scalar + prefetch | NEON + prefetch |
| --- | ---: | ---: | ---: | ---: |
| 32 KiB | 1.44 | 0.56 | 1.88 | 0.91 |
| 2 MiB | 2.07 | 0.96 | 1.89 | 1.01 |
| 32 MiB | 7.00 | 3.27 | 3.10 | 2.58 |
| 256 MiB | 15.51 | 8.70 | 6.06 | 6.13 |

The 32 KiB table showed a 2.56× batch throughput advantage for NEON over unrolled scalar. At 256 MiB, using the same 32-query lookahead brought the two implementations to about 6.1 ns/lookup. The matched scalar dependency control rose from 104 ns to 184 ns when the second read had to wait for the first. These are measurements of this machine and workload. DRAM traffic and bandwidth saturation were not measured.

Ross's [*Efficient Hash Probes on Modern Processors*](https://doi.org/10.1109/ICDE.2007.368997) compared a tuned Splash Table with other hash-table designs. The M5 experiment holds the layout and table contents fixed to measure individual changes to the probe. The [archived experiment](results/apple-m5-2026-12-02/) contains the original source, commands, and per-round CSVs. Use that source to reproduce the original sequence and harness.

## Developer checks

```sh
cmake --preset sanitize
cmake --build --preset sanitize --parallel
ctest --preset sanitize

# clang-format and clang-tidy are optional local tools.
cmake --build --preset release --target format-check
cmake -S . -B build/tidy -DCUCKOO_TIDY=ON
cmake --build build/tidy --parallel
```

CTest checks bucket and slot selection, SWAR mask edge cases, key conservation and legal placement, reference lookups over multiple seeds and loads, query distributions, prefetch tails, and dependent chains. Integration tests exercise threaded slices, command-line validation, and CSV analysis. CI does not use timing thresholds on shared runners.

Released under the [MIT License](LICENSE).
