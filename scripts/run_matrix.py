#!/usr/bin/env python3
"""Run a benchmark profile serially and retain one raw CSV per configuration."""

import argparse
import json
import platform
import shlex
import subprocess
import sys
from pathlib import Path


def cases(profile):
    if profile == "smoke":
        return [
            {"queries": 10003},
            {"queries": 10003, "load": 90, "hits": 73, "distribution": "hotspot", "threads": 3},
            {"queries": 10003, "mode": "dependent"},
        ]
    sizes = (32, 2048, 32768, 262144)
    config = [{"kib": kib, "hits": hits} for kib in sizes for hits in (0, 50, 100)]
    config += [{"kib": kib, "mode": "dependent"} for kib in sizes]
    config += [
        {"kib": 32768, "load": load, "distribution": dist}
        for load in (50, 75, 90, 95)
        for dist in ("uniform", "hotspot", "bucket-local")
    ]
    config += [{"kib": 262144, "distance": ahead} for ahead in (4, 8, 16, 64, 128, 256)]
    config += [{"kib": 524288, "threads": threads} for threads in (1, 2, 4, 8)]
    return config


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path, help="new directory for raw results")
    parser.add_argument("--profile", choices=("smoke", "research"), default="smoke")
    parser.add_argument("--rounds", type=int)
    parser.add_argument("--seed", type=int, action="append", help="repeat to use multiple seeds")
    args = parser.parse_args()
    if args.rounds is not None and not 1 <= args.rounds <= 10000:
        parser.error("--rounds must be in 1–10000")
    seeds = args.seed if args.seed else [20261202]
    if len(set(seeds)) != len(seeds) or any(not 0 <= seed < 1 << 64 for seed in seeds):
        parser.error("--seed requires distinct uint64 values")
    binary = args.binary.resolve(strict=True)
    rounds = args.rounds or (1 if args.profile == "smoke" else 7)
    args.output.mkdir()
    commands = {}
    for seed in seeds:
        for config in cases(args.profile):
            label = f"{len(commands) + 1:02d}-seed-{seed}"
            command = [str(binary), "--seed", str(seed), "--rounds", str(rounds)]
            for flag, value in config.items():
                command.extend((f"--{flag}", str(value)))
            commands[f"{label}.csv"] = command
    environment = {
        "system": platform.platform(),
        "machine": platform.machine(),
        "commands": commands,
    }
    (args.output / "manifest.json").write_text(json.dumps(environment, indent=2) + "\n")
    for filename, command in commands.items():
        print(shlex.join(command), file=sys.stderr)
        with (args.output / (filename + ".partial")).open("x") as output:
            subprocess.run(command, stdout=output, check=True)
        (args.output / (filename + ".partial")).rename(args.output / filename)


if __name__ == "__main__":
    main()
