import csv
import io
import subprocess
import sys
import unittest

PROGRAM = sys.argv.pop(1)


def run(*args):
    return subprocess.run([PROGRAM, *args], text=True, capture_output=True, timeout=15)


class CommandLine(unittest.TestCase):
    def rows(self, *args):
        result = run(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        rows = list(csv.DictReader(io.StringIO(result.stdout)))
        self.assertTrue(rows)
        return rows

    def test_independent_workers_match_with_uneven_slices(self):
        for distribution in ("uniform", "hotspot", "bucket-local"):
            with self.subTest(distribution=distribution):
                args = (
                    "--queries", "1003", "--rounds", "2", "--distribution", distribution,
                    "--hits", "73", "--distance", "16", "--load", "90",
                )
                one = self.rows(*args)
                three = self.rows(*args, "--threads", "3")
                self.assertEqual({row["threads"] for row in three}, {"3"})
                self.assertEqual({row["lookups"] for row in three}, {"1003"})
                self.assertEqual(len({row["checksum"] for row in one + three}), 1)
                self.assertEqual({row["round"] for row in one}, {"0", "1"})

    def test_dependent_and_selected_variants(self):
        rows = self.rows("--mode", "dependent", "--queries", "301", "--rounds", "2",
                         "--variant", "serial2", "--variant", "parallel2")
        self.assertEqual(len(rows), 4)
        self.assertEqual({row["hits_pct"] for row in rows}, {"100"})
        self.assertEqual({row["variant"] for row in rows}, {"serial2", "parallel2"})
        for round_id in ("0", "1"):
            self.assertEqual(len({r["checksum"] for r in rows if r["round"] == round_id}), 1)

    def test_invalid_options(self):
        for args in (
            ("--kib", "3"), ("--kib", "0"), ("--queries", "-1"), ("--seed", "12x"),
            ("--load", "96"), ("--hits", "101"), ("--threads", "0"), ("--distance", "0"),
            ("--variant", "nonexistent"), ("--mode", "dependent", "--threads", "2"),
            ("--mode", "dependent", "--hits", "50"), ("--mode", "dependent", "--variant", "scalar-unroll-pf"),
            ("--seed",), ("--unrecognized", "1"),
        ):
            with self.subTest(args=args):
                result = run(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("cuckoo-bench:", result.stderr)

    def test_help_and_variants(self):
        self.assertIn("Usage:", run("--help").stdout)
        names = {line.split("\t")[0] for line in run("--list-variants").stdout.splitlines()}
        self.assertIn("scalar-unroll", names)
        self.assertEqual(len(names & {"sse2", "neon"}), 1)


if __name__ == "__main__":
    unittest.main()
