import csv
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "summarize.py"
HEADER = (
    "seed,table_bytes,keys,load_pct,mode,hits_pct,distribution,threads,variant,"
    "prefetch_distance,lookups,round,elapsed_ns\n"
)
BASE = "42,32768,3481,85,batch,50,uniform,1,scalar-unroll,0,100"


class Summarize(unittest.TestCase):
    def run_file(self, *samples):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "samples.csv"
            path.write_text(HEADER + "\n".join(samples) + "\n")
            return subprocess.run([sys.executable, str(SCRIPT), str(path)],
                                  text=True, capture_output=True, timeout=10)

    def test_group_rounds_and_compute_statistics(self):
        result = self.run_file(
            BASE + ",0,200", BASE + ",1,400", BASE + ",2,600",
            BASE.replace("uniform", "hotspot") + ",0,500",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        groups = {row["distribution"]: row for row in csv.DictReader(result.stdout.splitlines())}
        self.assertEqual(groups["uniform"]["samples"], "3")
        self.assertEqual(groups["uniform"]["median_ns"], "4.000000")
        self.assertEqual(groups["uniform"]["mad_ns"], "2.000000")
        self.assertEqual(groups["hotspot"]["median_ns"], "5.000000")

    def test_reject_duplicate_rounds(self):
        result = self.run_file(BASE + ",0,200", BASE + ",0,200")
        self.assertEqual(result.returncode, 1)
        self.assertIn("repeated round", result.stderr)


if __name__ == "__main__":
    unittest.main()
