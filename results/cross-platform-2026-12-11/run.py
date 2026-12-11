import csv
import hashlib
import json
import os
import platform
import shlex
import shutil
import subprocess
import sys
import time
from pathlib import Path


def run(args, **options):
    return subprocess.run(args, check=True, text=True, **options)


def read(path):
    try:
        return Path(path).read_text().strip()
    except OSError:
        return None


def cpu_ticks():
    stats = {}
    for line in Path('/proc/stat').read_text().splitlines():
        key, *values = line.split()
        if key.startswith('cpu') and key[3:].isdigit():
            tick = list(map(int, values[:8]))
            stats[int(key[3:])] = (sum(tick), tick[3] + tick[4])
    return stats


def cpu_list(spec):
    for item in spec.split(','):
        lo, _, hi = item.partition('-')
        yield from range(int(lo), int(hi or lo) + 1)


def pin_cpu():
    allowed = sorted(os.sched_getaffinity(0))
    first = cpu_ticks()
    time.sleep(1.5)
    second = cpu_ticks()
    choices = []
    for cpu in allowed:
        if len(allowed) > 2 and cpu == 0:
            continue
        spec = read(f'/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list')
        siblings = list(cpu_list(spec)) if spec else [cpu]
        idle = []
        for sibling in siblings:
            t0, i0 = first[sibling]
            t1, i1 = second[sibling]
            idle.append((i1 - i0) / max(1, t1 - t0))
        choices.append((min(idle), idle[siblings.index(cpu)], -cpu, siblings))
    idle, _, negative_cpu, siblings = max(choices)
    cpu = -negative_cpu
    os.sched_setaffinity(0, {cpu})
    return cpu, siblings, idle


def machine_metadata():
    if platform.system() == 'Darwin':
        def sysctl(key):
            return run(['sysctl', '-n', key], capture_output=True).stdout.strip()

        return dict(model=sysctl('machdep.cpu.brand_string'), cpu=None,
                    affinity='user-interactive QoS; no fixed core',
                    caches=[dict(level=level, size_bytes=int(sysctl(
                        f'hw.perflevel0.{key}')), type=kind)
                            for level, key, kind in ((1, 'l1dcachesize', 'Data'),
                                                     (2, 'l2cachesize', 'Unified'))],
                    cache_line_size=int(sysctl('hw.cachelinesize')))
    cpu, siblings, idle = pin_cpu()
    cpu_root = Path(f'/sys/devices/system/cpu/cpu{cpu}')
    caches = [{key: read(path / key) for key in ('level', 'type', 'size', 'coherency_line_size')}
              for path in sorted((cpu_root / 'cache').glob('index*'))]
    model = next((line.split(':', 1)[1].strip() for line in run(['lscpu'], capture_output=True).stdout.splitlines()
                  if line.startswith('Model name:')), '')
    return dict(model=model, cpu=cpu, siblings=siblings, pre_run_idle_fraction=idle, caches=caches,
                scaling_governor=read(cpu_root / 'cpufreq/scaling_governor'),
                package_id=read(cpu_root / 'topology/physical_package_id'))


def main():
    compiler, revision = sys.argv[1:]
    compiler_version = run([compiler, '--version'], capture_output=True).stdout.splitlines()[0]
    binary = 'build/cuckoo-bench'
    if shutil.which('cmake'):
        run(['cmake', '-S', '.', '-B', 'build', '-DCMAKE_BUILD_TYPE=Release',
             '-DBUILD_TESTING=OFF', '-DCMAKE_CXX_COMPILER=' + compiler], stdout=sys.stderr)
        run(['cmake', '--build', 'build', '--parallel', '2'], stdout=sys.stderr)
        command = json.loads(Path('build/compile_commands.json').read_text())[0]['command']
        flags = [v for v in shlex.split(command) if v.startswith('-') and v not in ('-o', '-c') and not v.startswith('-I')]
    else:
        Path('build').mkdir()
        common = ['-std=c++20', '-O3', '-DNDEBUG', '-pthread']
        flags = [*common, '-fno-tree-loop-vectorize', '-fno-tree-slp-vectorize']
        run([compiler, *flags, '-c', 'src/kernels.cpp', '-o', 'build/kernels.o'])
        run([compiler, *common, 'src/main.cpp', 'build/kernels.o', '-o', binary])
    metadata = dict(revision=revision, system=platform.system(), architecture=platform.machine(),
                    kernel=platform.release(), compiler=compiler_version, kernel_flags=flags,
                    **machine_metadata(),
                    before_load=os.getloadavg(), binary_sha256=hashlib.sha256(Path(binary).read_bytes()).hexdigest())
    out = Path('measurements')
    out.mkdir()
    checks = []
    case_list = [(kib, mode, hits) for kib in (32, 2048, 32768, 262144)
                 for mode, hits in (('batch', 0), ('batch', 50), ('batch', 100), ('dependent', 100))]
    case_list.append((524288, 'batch', 50))
    for seed in (20261202, 20261203):
        for kib, mode, hits in case_list:
            command = [binary, '--seed', str(seed), '--kib', str(kib), '--mode', mode, '--hits', str(hits),
                       '--rounds', '9', '--distance', '32', '--queries',
                       str(max(2 ** 21, kib * 16) if mode == 'batch' else 2 ** 20)]
            start = time.monotonic()
            result = run(command, capture_output=True, timeout=160)
            name = f'{seed}-{kib}-{mode}-{hits}.csv'
            rows = list(csv.DictReader(result.stdout.splitlines()))
            variants = {r['variant'] for r in rows}
            if len(variants) != (11 if mode == 'batch' else 9) or len(rows) != 9 * len(variants):
                raise ValueError(f'{name}: unexpected sample count: {len(rows)}')
            for round_id in range(9):
                subset = [r for r in rows if int(r['round']) == round_id]
                if len(subset) != len(variants) or {r['variant'] for r in subset} != variants or len({
                        r['checksum'] for r in subset}) != 1:
                    raise ValueError(f'{name}: round {round_id} has disagreeing variants')
            (out / name).write_text(result.stdout)
            checks.append(dict(file=name, rows=len(rows), command=command))
            print(name, len(rows), round(time.monotonic() - start, 2), file=sys.stderr, flush=True)
    metadata.update(after_load=os.getloadavg(), cases=checks)
    (out / 'manifest.json').write_text(json.dumps(metadata, indent=2) + chr(10))


if __name__ == '__main__':
    main()
