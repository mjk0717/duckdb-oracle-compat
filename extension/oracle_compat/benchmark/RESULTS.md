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

## Conversions and empty strings

The reference executable is the Windows x64 Release compatibility shell at `c692f51ccb`. The second executable contains the conversion changes. Both used one DuckDB thread pinned to the same logical processor on the Ryzen 7 5800X. The fixture holds one million rows. Each invocation of the script runs the executables in A, B, B, A order. It checks results from every query against the first warm-up and excludes data creation and two warm-up passes from the timings.

```sh
python extension/oracle_compat/benchmark/conversions.py build/oracle/duckdb-c692f51ccb.exe build/oracle/duckdb.exe --rounds 14
```

Use the same processor affinity for both executables. Run the command three times. Each run has 28 timed executions per query per executable. The time columns show medians of the three per-run medians in milliseconds. The change column is the median of the three paired changes. The numeric filter and arithmetic baseline use a numeric constant in place of numeric text. For nullable concatenation the baseline uses `concat(a,b)` to get equivalent results for the fixture, which always has a non-null second column. The other cases use identical SQL.

| Case | Before ms | After ms | Change | Individual runs |
|---|---:|---:|---:|---:|
| numeric filter | 1.25755 | 1.29400 | +0.20% | -0.44% / +0.20% / +3.19% |
| arithmetic | 1.32090 | 1.34290 | +1.45% | +1.45% / +0.11% / +4.61% |
| union all + row | 1.35830 | 1.40230 | +3.36% | +1.77% / +4.42% / +3.36% |
| union all 1M+1M | 1.62045 | 1.81430 | +13.12% | +2.29% / +13.12% / +14.22% |
| NVL | 3.94770 | 3.82085 | -3.21% | -4.81% / -3.21% / -2.82% |
| NVL2 | 2.20975 | 2.20525 | -0.20% | -1.56% / -0.20% / +2.37% |
| text scan | 24.35560 | 24.01185 | -1.04% | -0.69% / -1.04% / -1.64% |
| text &#124;&#124; text | 38.66700 | 38.86680 | -0.03% | -0.70% / +0.92% / -0.03% |
| text &#124;&#124; number | 38.51700 | 38.96715 | +0.66% | +0.66% / +4.66% / -1.75% |
| nullable &#124;&#124; | 43.13535 | 40.47365 | -6.92% | -6.92% / -5.58% / -6.93% |
| listagg | 21.56555 | 21.29875 | -1.52% | -3.99% / -1.18% / -1.52% |
| trim | 77.85825 | 15.93130 | -79.61% | -79.74% / -79.07% / -79.61% |
| substr | 29.53275 | 30.05815 | +1.78% | +2.03% / +1.78% / +1.54% |
| replace | 46.84660 | 46.46015 | -1.05% | -1.05% / -0.40% / -1.28% |
| replace delete | 43.59205 | 43.30105 | -0.68% | -0.68% / -0.49% / -1.16% |

The 1M + 1M UNION ALL case varied with the workload. The fixed-order median was 13.12% slower (about 0.19 ms). Reversing query order on alternate rounds with `--rounds 16 --alternate-order` measured +1.11%. Two focused runs on the same wide table with 128 samples per version measured -2.68% and +2.04% for direct execution, and -6.03% and -0.74% for prepared execution. A 5M + 5M narrow table check with 48 samples measured -1.53% direct and +2.01% prepared. The fixed-order slowdown remains unexplained. The group check runs at bind time and does not introduce a per-row cast for matching numeric columns. These measurements do not establish performance parity for other workloads.

The TRIM inputs already have non-space ASCII boundaries. A boundary check avoids decoding the full string in this case. This speedup does not generalize to padded data. SUBSTR took an extra 0.53 ms per million values in the median run. Empty results are marked during the write. No general scan of string columns was added.

### File load check

The Parquet fixture contained one million rows with a BIGINT key and one VARCHAR column. Every tenth value was zero-byte text, another tenth was NULL and the remainder used `'text-item-' || i`. Alternating `CREATE OR REPLACE TEMP TABLE ... AS SELECT` in A, B, B, A order for 16 timed loads per variant took 41.91 ms without an extra projection and 44.81 ms with `CASE WHEN strlen(s)=0 THEN NULL ELSE s END` (+6.91%). Non-null counts were 900,000 and 800,000 respectively. The second table contained no zero-byte text. This measures the explicit SQL workaround on one file and one text column. The reader and the storage layer keep their native handling of empty text.

### Regression coverage

The seven compatibility SQL files passed under default settings, with the optimizer disabled and with warnings treated as errors. A broader selection including the compatibility suite, casts, set operators, CTEs, parser, joins, aggregate strings and related tests yielded 599 passes, 18 failures and six skips. These are file counts. This was a selected suite on the compatibility build. It did not use an Oracle server.

The first failing assertions in the unmodified upstream files break down as follows.

* Eight rely on distinct empty text, strict NULL concatenation or related plans. These include three join tests, four cast tests and a dollar-quoted literal test.
* Two expect a NULL separator to produce a NULL `string_agg` result.
* Five expect cross-group positional set operations to succeed.
* One checks DuckDB's conversion error text for an invalid numeric string. The compatibility build rejects the literal during binding.
* Two expect a syntax error for `MINUS`, which this fork already accepted before the conversion changes.

The skipped files require `legacy_parser` (1), `tpch` (4) and `tpcds` (1).

## Dates and intervals

The Windows x64 Release reference shell is the same fork at `f1f4b4a6d6`. The candidate adds date and interval support. The command below ran three times on the same logical processor with one DuckDB thread. Each run compares the two versions in A, B, B, A order, reverses query order on alternate rounds, and checks the results. Each executable has 20 timed samples per case per run, excluding two warm-up passes per session. Times in milliseconds are the medians of the three per-run medians. The change is the median paired percentage.

```sh
python extension/oracle_compat/benchmark/datetime_ops.py build/oracle/duckdb-f1f4b4a6d6.exe build/oracle/duckdb.exe --rounds 10 --alternate-order
```

The one-million-row fixture has days of month 1 through 27. This gives identical results for ADD_MONTHS and the reference month offset. Month ends and invalid dates are tested separately. The fractional day reference adds 12 hours. The NUMTODSINTERVAL reference uses to_seconds on whole numbers. The final two cases compare a DATE column in the reference build with an equivalent midnight TIMESTAMP_S column in the candidate. This storage comparison includes the return type of subtraction, which changes from whole days to fractional days. It does not isolate the cost of physical width.

| Case | Before ms | After ms | Change | Individual runs |
|---|---:|---:|---:|---:|
| numeric control | 1.27450 | 1.26135 | -1.61% | -0.91% / -1.61% / -2.34% |
| DATE + integer | 3.71775 | 3.70290 | -0.49% | -0.49% / -0.58% / -0.36% |
| DATE - DATE | 1.67920 | 1.51420 | -9.70% | -8.02% / -9.70% / -9.94% |
| fractional day | 24.38035 | 11.13370 | -54.25% | -54.48% / -54.14% / -54.25% |
| DATE + hour | 24.48975 | 13.97890 | -42.90% | -43.15% / -42.82% / -42.90% |
| TIMESTAMP + day | 16.79150 | 16.66175 | -0.80% | -0.80% / -0.34% / -1.06% |
| TIMESTAMP + month | 31.96935 | 27.81030 | -12.84% | -13.13% / -12.21% / -12.84% |
| ADD_MONTHS | 37.30055 | 30.92365 | -16.93% | -16.93% / -17.20% / -16.93% |
| NUMTODSINTERVAL | 10.10780 | 8.72300 | -13.70% | -13.70% / -14.68% / -12.66% |
| scale interval | 13.20615 | 8.72955 | -33.81% | -33.81% / -34.04% / -33.62% |
| storage filter | 4.11495 | 2.53455 | -38.54% | -37.36% / -38.54% / -38.85% |
| storage day diff | 1.62990 | 3.78885 | +131.68% | +133.33% / +130.22% / +131.68% |

The storage trade-off depends on the query. The range filter was faster with second-resolution storage in this run. The cost of subtracting dates and summing elapsed days more than doubled. Keep DATE for day-only columns and choose ORACLE_DATE explicitly for time of day. No files were migrated.

A fixed interval on TIMESTAMP retains the built-in monotone operator when the interval has no months. The row-group pruning regression test passed after this change. The benchmark does not cover every format, variable-length interval parsing, time zone conversion, month-end errors or high-concurrency workloads.

### Validation

All eight extension SQL files passed under default settings, with the optimizer disabled and with warnings treated as errors. An independent check against Python's proleptic Gregorian calendar found zero ADD_MONTHS mismatches across 15,120 combinations of day, month, year and signed offset. The fixture covered 18 selected years from 1500 through 2400, days 1, 15, 16, 27, 28, the final two days of each month and ten offsets from -25 to +25. A file-backed check reopened a table and a view with a leap-day timestamp and an interval crossing midnight.

The wider run used `--test-config extension/oracle_compat/test/linked.json` to load the extension in the test harness. Of 710 selected SQL files, 670 passed, 34 failed and six required unavailable extensions. The failures include all 18 files already noted for the conversion run. The other 16 first differences cover date cast results and diagnostics, accepted calendar ranges and infinities, interval precision and normalization, and mixed interval-family operations. No upstream expectations were edited. These tests used the local Windows fork and the Oracle reference documentation. No live Oracle database was used.

## Oracle format models

The Windows x64 Release reference is `70aaff3f3e`. Each case processed one million rows on one DuckDB thread. Both shells ran on logical CPU 6. Each run followed A, B, B, A order with two warm-up passes per session and four timed rounds per session. Query order reverses on alternate rounds. The table reports medians across three runs, with eight timed executions per build per run. The percentage column uses the median of paired changes. The harness compares every aggregate result with the reference.

```sh
python extension/oracle_compat/benchmark/format_ops.py build/oracle/duckdb-70aaff3f3e.exe build/oracle/duckdb.exe --rounds 4 --alternate-order
```

The first eight rows use the same SQL in both versions. The last three compare new masks with expressions that return the same output on this fixture. The references use the previous `YY` parser for dates in 2000–2019, `strftime(d,'%A')` for unpadded English weekday names and `printf('%,.2f',n)` for positive grouped numbers with a fractional part of 0.25.

| Case | Before ms | After ms | Change | Individual runs |
|---|---:|---:|---:|---:|
| date control | 1.75830 | 1.70025 | -3.73% | -5.35% / -1.63% / -3.73% |
| TO_DATE compact | 60.41605 | 30.90150 | -48.85% | -49.22% / -48.51% / -48.85% |
| TO_DATE separated | 64.25335 | 32.82550 | -48.96% | -48.96% / -48.84% / -49.00% |
| TO_DATE time | 77.91350 | 33.68940 | -56.81% | -56.76% / -56.81% / -56.88% |
| TO_CHAR date | 69.77535 | 48.87265 | -30.03% | -30.50% / -30.03% / -29.64% |
| TO_CHAR time | 84.21530 | 47.28805 | -43.85% | -43.85% / -43.44% / -44.24% |
| TRUNC month | 31.49510 | 31.11690 | -1.20% | -1.20% / -0.57% / -1.34% |
| TRUNC number | 3.05560 | 2.96795 | -2.87% | -3.63% / -2.87% / -0.44% |
| RR date | 60.68835 | 53.70730 | -11.70% | -11.70% / -11.15% / -11.96% |
| FMDay | 73.13140 | 57.21260 | -21.69% | -21.25% / -21.83% / -21.69% |
| grouped decimal | 174.93735 | 57.95935 | -66.87% | -67.07% / -66.87% / -66.76% |

An intermediate build took 1.14% longer for `TO_CHAR` with a timestamp. A subsequent build took 4.99% longer for the matching `TO_DATE` input. The final implementation uses fixed offsets for four common layouts, writes directly into the output vector and falls back to the general input parser for noncanonical text. The measurements cover bulk queries with constant masks. Short ad hoc SQL, alternative separators, locale-specific names and concurrency can have different costs.

### Validation

All nine extension SQL files passed under the default settings, with optimization disabled and with warnings treated as errors. The wider linked run had 671 passes, 34 failures and six skips. The same 34 upstream files failed at the reference commit. The skipped tests require the legacy parser, TPC-DS or TPC-H. No upstream test expectations were changed.

A separate check compared 10,000 generated dates and times from years 1–9999 and fixed-point numbers against Python datetime and Decimal rounding with no mismatches. A saved view using the three conversion and truncation functions also returned the expected results after reopening the database. The checks used the [Oracle format documentation](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Format-Models.html). No live Oracle database was used.

## Oracle analytics and reporting

The reference shell is the Oracle compatibility build at `9e1e7673a7`. The fixture has one million rows, 1,000 departments and ties for the most recent period. Each process ran on the same logical CPU with one DuckDB thread. After two warm-ups per process the script timed eight executions of each query per build in ABBA order. It checked each output against the reference, including a checksum of the ordered strings. To repeat one run with the two shells available locally, use

```powershell
python extension/oracle_compat/benchmark/analytics.py build/oracle/duckdb-9e1e7673a7.exe build/oracle/duckdb.exe --rounds 4 --alternate-order
```

The three summary columns give independent medians across three runs. A negative percentage means less elapsed time. The group control uses identical SQL. The remaining pairs in [analytics.py](analytics.py) compare expressions producing the same results on the fixture. The reference for KEEP max uses an explicit sort key and `arg_min_null`. KEEP sum uses a windowed dense rank, a filter and a sum. Numeric bucket uses CASE and floor. Report share uses division by a window sum with NULLIF.

| Case | Before ms | After ms | Change | Individual runs |
|---|---:|---:|---:|---:|
| group control | 3.94915 | 3.91995 | -0.74% | -0.74% / -2.78% / +2.05% |
| report share | 18.99755 | 17.76715 | -6.84% | -6.84% / -7.69% / -5.08% |
| ordered list | 154.94995 | 158.96830 | +2.49% | +0.74% / +2.49% / +3.08% |
| KEEP max | 26.35780 | 26.58270 | -0.92% | -0.92% / -1.83% / +9.53% |
| KEEP sum | 195.69510 | 14.39995 | -92.62% | -92.60% / -92.62% / -92.72% |
| running fill | 215.33260 | 214.33260 | -0.46% | -0.34% / -0.46% / -0.82% |
| percentile | 29.56360 | 29.65760 | +0.86% | +0.86% / -0.08% / +0.98% |
| hypothetical rank | 3.56155 | 3.59875 | +0.59% | +1.72% / +0.19% / +0.59% |
| standard deviation | 7.37715 | 7.36450 | -0.15% | -0.15% / -1.75% / +0.19% |
| numeric bucket | 8.73565 | 5.76215 | -34.25% | -34.42% / -34.25% / -29.80% |

KEEP sum maintains the best key and the sum for its ties in each group, avoiding a window sort. An early hypothetical RANK implementation took 5.99810 ms against 3.64250 ms (+63.35%). Removing an unnecessary COALESCE in the aggregate filter restored the simple comparison for a non-NULL constant with NULLS LAST.

Ordered LISTAGG took 2.49% longer across builds. Its physical plan matched the explicit expression. As a separate control, running both expressions on the new shell with `--rounds 8 --alternate-order` gave 160.73550 ms for native ordering and 160.08100 ms for WITHIN GROUP (-0.41%). Analytic percentile and hypothetical rank measured -1.45% and -1.33% in that control. These timings cover this data distribution and hardware only.

### Validation

All ten extension SQL files passed with default settings, with the optimizer disabled and with warnings treated as errors. The wider linked run had 799 passes, 36 failures and nine skips. The 34 failures in the previous run recurred. Two additional window tests in the expanded suite (`test_quantile_window.test` and `test_window_order_collate.test`) depend on NULL concatenation and empty-string behavior. Both differences also reproduced on the reference shell. The skips require the legacy parser, TPC-DS or TPC-H. No upstream test expectations were edited.

All 448 hypothetical rank results agreed with inserting the target row and computing the corresponding window functions. A separate four-thread check on 400,000 rows compared KEEP with long composite keys, NTH_VALUE FROM LAST and WIDTH_BUCKET against explicit equivalents. A saved analytics view returned the expected results after reopening the database. Validation used the [Oracle SQL references and examples](../README.md#analytics-and-reporting) and local DuckDB builds. It did not include a live Oracle instance.
