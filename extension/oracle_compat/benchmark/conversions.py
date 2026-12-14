"""Compare a previous compatibility shell and the current one using the same input and result checks."""

import argparse
import re
import statistics
import subprocess
from pathlib import Path

SETUP = """
SET threads=1;
SET enable_progress_bar=false;
CREATE TABLE items AS
SELECT i, 'item-' || i AS s, 'suffix-' || (i % 100) AS b,
       CASE WHEN i%5<>0 THEN 'item-' || i END AS a,
       CASE WHEN i%5<>0 THEN i END AS k
FROM range(1000000) t(i);
"""

# The left query uses the old binary. Where the dialect differs, use an equivalent explicit expression.
CASES = [
    ("numeric filter", "SELECT sum(i) FROM items WHERE i >= 400000", "SELECT sum(i) FROM items WHERE i >= '400000'"),
    ("arithmetic", "SELECT sum(i+2) FROM items", "SELECT sum(i+'2') FROM items"),
    ("union all + row", "SELECT sum(i) FROM (SELECT i FROM items UNION ALL SELECT 42) u"),
    ("union all 1M+1M", "SELECT sum(i) FROM (SELECT i FROM items UNION ALL SELECT i FROM items) u"),
    ("NVL", "SELECT sum(nvl(k,0)) FROM items"),
    ("NVL2", "SELECT sum(nvl2(k,1,0)) FROM items"),
    ("text scan", "SELECT count(a),sum(length(s)) FROM items"),
    ("text || text", "SELECT sum(length(s||b)) FROM items"),
    ("text || number", "SELECT sum(length(b||i)) FROM items"),
    ("nullable ||", "SELECT sum(length(concat(a,b))) FROM items", "SELECT sum(length(a||b)) FROM items"),
    ("listagg", "SELECT length(listagg(a,'')) FROM items"),
    ("trim", "SELECT sum(length(trim(s))) FROM items"),
    ("substr", "SELECT sum(length(substr(s,2,4))) FROM items"),
    ("replace", "SELECT sum(length(replace(s,'item','code'))) FROM items"),
    ("replace delete", "SELECT sum(length(replace(s,'item',''))) FROM items"),
]


def run(shell, side, rounds, alternate_order, setup, cases):
    queries = [case[min(side + 1, len(case) - 1)] + ";" for case in cases]
    sql = [setup, *queries, *queries, ".timer on 9"]
    order = []
    for iteration in range(rounds):
        indices = list(range(len(queries)))
        if alternate_order and iteration % 2:
            indices.reverse()
        order.extend(indices)
        sql.extend(queries[i] for i in indices)
    process = subprocess.run(
        [str(shell.resolve()), "-batch", "-no-init", "-bail", "-noheader", "-csv", ":memory:"],
        input="\n".join(sql) + "\n",
        text=True,
        stdout=subprocess.PIPE,
        check=True,
    )
    times = []
    rows = []
    for line in process.stdout.splitlines():
        match = re.match(r"Run Time \(s\): real ([0-9.]+)", line)
        if match:
            times.append(float(match[1]) * 1000)
        elif line.strip():
            rows.append(line)
    if len(times) != rounds * len(cases) or len(rows) != (rounds + 2) * len(cases):
        raise RuntimeError(f"Unexpected CLI output from {shell}")
    # Restore the case order before cross-checking results or aggregating timings.
    restored = sorted(range(len(order)), key=lambda i: (i // len(queries), order[i]))
    warmup = 2 * len(queries)
    return rows[:warmup] + [rows[warmup + i] for i in restored], [times[i] for i in restored]


def main(setup=SETUP, cases=CASES):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--rounds", type=int, default=10)
    parser.add_argument("--alternate-order", action="store_true", help="Reverse query order every other round")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    reference = None
    timings = [[], []]
    for side in (0, 1, 1, 0):
        results, times = run((args.before, args.after)[side], side, args.rounds, args.alternate_order, setup, cases)
        if reference is None:
            reference = results[: len(cases)]
        for index, row in enumerate(results):
            case = index % len(cases)
            if row != reference[case]:
                raise RuntimeError(f"{cases[case][0]} result mismatch: {row} vs {reference[case]}")
        timings[side].extend(times)
    print(f"One million rows, single thread, {2 * args.rounds} executions per query per build")
    print("Case                Before ms    After ms     Delta")
    for index, case in enumerate(cases):
        left, right = [statistics.median(group[index :: len(cases)]) for group in timings]
        print(f"{case[0]:18} {left:10.5f} {right:11.5f} {100 * (right / left - 1):+8.2f}%")


if __name__ == "__main__":
    main()
