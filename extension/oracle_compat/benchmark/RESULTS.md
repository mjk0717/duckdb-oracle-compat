# Oracle SQL compatibility benchmark

Measured on 2026-12-14 with the Windows x64 Release shell, MSVC, AMD Ryzen 7 5800X and one DuckDB thread. Native and compatibility SQL ran on the same binary and in-memory data. This compares SQL forms within the fork. It gives no measurement of an Oracle server or a separate stock DuckDB build.

Run `python extension/oracle_compat/benchmark/compare.py build/oracle/duckdb.exe` three times. The script checks result equality and alternates execution order. Each value below is the median of the three run medians in milliseconds. N counts timed executions per SQL form per run. Prepared runs exclude preparation. Small differences can reflect run-to-run variation.

| Case | Mode | N | Native ms | Oracle syntax ms | Change |
| --- | --- | ---: | ---: | ---: | ---: |
| Outer join, 1M and 500K rows | Direct | 20 | 11.88675 | 11.85430 | −0.27% |
| Outer join, 1M and 500K rows | Prepared | 20 | 11.70015 | 11.83810 | +1.18% |
| LEVEL generation, 1M rows | Direct | 20 | 3.05220 | 3.37925 | +10.72% |
| LEVEL generation, 1M rows | Prepared | 20 | 2.82370 | 2.83335 | +0.34% |
| ROWNUM limit, 500K of 2M rows | Direct | 20 | 1.13485 | 1.14290 | +0.71% |
| ROWNUM limit, 500K of 2M rows | Prepared | 20 | 0.88960 | 0.89035 | +0.08% |
| Tree with cycle checks, 65,535 rows | Direct | 20 | 11.67425 | 11.94175 | +2.29% |
| Tree with cycle checks, 65,535 rows | Prepared | 20 | 11.34610 | 11.61830 | +2.40% |
| Acyclic baseline versus checked traversal | Direct | 20 | 3.03465 | 12.35815 | +307.23% |
| DECODE aggregate, 2M rows | Direct | 30 | 10.50330 | 10.48385 | −0.19% |
| NVL and NVL2 aggregate, 2M rows | Direct | 60 | 10.90510 | 10.77730 | −1.17% |
| SELECT 1 with and without FROM DUAL | Direct | 200 | 0.14400 | 0.18160 | +26.11% |
| SELECT 1 with and without FROM DUAL | Prepared | 200 | 0.06050 | 0.06180 | +2.15% |

## Interpretation

* The series plan can discard the one-row DUAL input when its value is unused. The remaining direct gap of about 0.33 ms drops to 0.01 ms with prepared execution. This is consistent with extra work during parsing and planning.
* The checked tree baseline tracks row identifiers and tests for loops. The acyclic baseline omits the path, row numbering and input materialization. The 4.07× ratio measures the combined cost of those differences. Both versions returned the same count and depth sum on the acyclic fixture. Never use the unchecked query on data that may contain cycles.
* The tree case is a depth aggregate. It does not cover deep chains, path display, sorting siblings, leaf checks or many-to-many graphs. Their costs depend on depth and path count.
