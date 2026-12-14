"""Compare native and compatibility SQL in the same DuckDB CLI build."""

import argparse
import re
import statistics
import subprocess
from pathlib import Path


SETUP = """
SET threads = 1;
SET enable_progress_bar = false;
"""

TABLE = """
CREATE TABLE sample AS
SELECT CASE WHEN i % 7 <> 0 THEN (i % 100000)::DECIMAL(12,2) END AS amount,
       CASE WHEN i % 3 <> 0 THEN i END AS key_id
FROM range(2000000) t(i);
"""

SMALL = [
    ("NVL", "SELECT coalesce(NULL, 42)", "SELECT nvl(NULL, 42)"),
    ("NVL2", "SELECT CASE WHEN 1 IS NOT NULL THEN 'a' ELSE 'b' END", "SELECT nvl2(1, 'a', 'b')"),
    ("DUAL", "SELECT 1", "SELECT 1 FROM dual"),
    ("NUMBER", "SELECT 1::DECIMAL(10,2)", "SELECT 1::NUMBER(10,2)"),
    ("VARCHAR2", "SELECT 's'::VARCHAR(10)", "SELECT 's'::VARCHAR2(10)"),
    ("BINARY_DOUBLE", "SELECT 1::DOUBLE", "SELECT 1::BINARY_DOUBLE"),
]

AGGREGATE = (
    "2M rows",
    "SELECT sum(coalesce(amount, 0)), sum(CASE WHEN key_id IS NOT NULL THEN 1 ELSE 0 END) FROM sample",
    "SELECT sum(nvl(amount, 0)), sum(nvl2(key_id, 1, 0)) FROM sample",
)


def compare(shell, label, native, compat, *, prepared=False, rounds=100, setup=""):
    sql = [SETUP, setup]
    if prepared:
        sql.extend([f"PREPARE a AS {native};", f"PREPARE b AS {compat};"])
        native, compat = "EXECUTE a", "EXECUTE b"
    queries = [native + ";", compat + ";"]
    # Reverse order every round and exclude warm-up and setup from the timer.
    order = [0, 1, 1, 0] * rounds
    warmup = queries * 3
    sql.extend([*warmup, ".timer on 9", *(queries[index] for index in order)])
    result = subprocess.run(
        [str(shell.resolve()), "-no-init", "-batch", "-bail", "-noheader", "-csv", ":memory:"],
        input="\n".join(sql) + "\n",
        text=True,
        stdout=subprocess.PIPE,
        check=True,
    )
    rows = []
    times = [[], []]
    elapsed = []
    for line in result.stdout.splitlines():
        match = re.match(r"Run Time \(s\): real ([0-9.]+)", line)
        if match:
            elapsed.append(float(match[1]) * 1000)
        elif line.strip():
            rows.append(line)
    if len(rows) != len(order) + len(warmup) or len(set(rows)) != 1:
        raise RuntimeError(f"{label}: unexpected results ({len(rows)} rows): {rows[:6]}")
    if len(elapsed) != len(order):
        raise RuntimeError(f"Expected {len(order)} CLI timings, got {len(elapsed)}")
    for index, ms in zip(order, elapsed):
        times[index].append(ms)
    left, right = map(statistics.median, times)
    mode = "prepared" if prepared else "direct"
    print(f"{label:14} {mode:9} {2 * rounds:4} {left:10.5f} {right:10.5f} {100 * (right / left - 1):+7.2f}%")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shell", type=Path)
    cli = parser.parse_args().shell
    print("Case           Mode         N  Native ms  Compat ms    Delta")
    for case in SMALL:
        compare(cli, *case)
        compare(cli, *case, prepared=True)
    compare(cli, *AGGREGATE, rounds=30, setup=TABLE)
