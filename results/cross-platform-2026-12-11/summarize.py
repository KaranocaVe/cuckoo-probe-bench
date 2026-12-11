import csv
import json
import statistics as stats
import sys
from collections import defaultdict
from pathlib import Path

out = Path(sys.argv[1])
fields = ['slug', 'platform', 'kib', 'seed', 'hits', 'mode', 'scalar_branch', 'scalar',
          'simd', 'simd_index', 'scalar_prefetch', 'simd_prefetch', 'parallel2', 'serial2']
fields += ['simd_speedup', 'simd_speedup_prefetch', 'scalar_prefetch_speedup',
           'simd_prefetch_speedup', 'serial_penalty']
with (out / 'medians.csv').open('w', newline='') as summary:
    writer = csv.DictWriter(summary, fieldnames=fields)
    writer.writeheader()
    for path in sorted(out.glob('*/samples.csv')):
        manifest = json.loads(path.with_name('manifest.json').read_text())
        arm = manifest['architecture'] in ('aarch64', 'arm64')
        simd = 'neon' if arm else 'sse2'
        names = {'scalar_branch': 'scalar-branch', 'scalar': 'scalar-unroll', 'simd': simd,
                 'simd_index': simd + '-index', 'scalar_prefetch': 'scalar-unroll-pf',
                 'simd_prefetch': simd + '-pf', 'parallel2': 'parallel2', 'serial2': 'serial2'}
        groups = defaultdict(lambda: defaultdict(list))
        with path.open(newline='') as source:
            for row in csv.DictReader(source):
                group = (int(row['table_bytes']) // 1024, int(row['seed']), int(row['hits_pct']), row['mode'])
                groups[group][row['variant']].append(int(row['elapsed_ns']) / int(row['lookups']))
        for (kib, seed, hits, mode), by_variant in sorted(groups.items()):
            medians = {column: stats.median(by_variant[name]) for column, name in names.items()
                       if name in by_variant}
            summary_row = dict(slug=path.parent.name, platform=manifest['model'], kib=kib, seed=seed,
                               hits=hits, mode=mode, **medians)
            for column, numerator, denominator in (
                ('simd_speedup', 'scalar', 'simd'),
                ('simd_speedup_prefetch', 'scalar_prefetch', 'simd_prefetch'),
                ('scalar_prefetch_speedup', 'scalar', 'scalar_prefetch'),
                ('simd_prefetch_speedup', 'simd', 'simd_prefetch'),
                ('serial_penalty', 'serial2', 'parallel2'),
            ):
                if numerator in medians and denominator in medians:
                    summary_row[column] = medians[numerator] / medians[denominator]
            writer.writerow(summary_row)
