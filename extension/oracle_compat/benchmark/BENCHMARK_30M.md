# DuckDB Oracle compatibility benchmarks on 30 million rows

2026-12-14 · Windows x64 · `oracle-compat` · Engine code remained fixed during measurement.

The [171-case rerun](BENCHMARK_30M_RERUN.md) adds 23 join cases and discards the first full run on each side. This report preserves the original 148 comparisons.

The clearest opportunities involve weekday formatting, YEAR TO MONTH differences, date WIDTH_BUCKET, integer NUMTOYMINTERVAL and single-key CUME_DIST. Each needs a narrow input check and tests for error behavior. Complex hierarchies require particular care with cycle detection, paths and sibling order.

- All 148 pairs agreed on the checks used, including counts, sums, hash sums and rounded statistics. Checksums provide partial coverage of individual rows.
- In 10 pairs TO-BE took at least 20% and 10 ms longer. Eight relate to the five candidates below. The remaining two involve a reference expression that skips month-end checks and a difference in storage width.
- TO-BE took at least 500 ms in 16 cases. H02 took 9.99 s across 30 batches of one million rows. H01 took 1.25 s in a single 30M-row query.
- Thresholds flag cases for review. They establish neither an SLA nor statistical significance. Features overlap, so adding elapsed times would double-count work.

[Raw measurements](scale30m.csv) · [Benchmark runner](scale30m.py) · [Full results](#full-results) · [Additional join tests](#additional-join-tests) · [Reproduction](#reproduction)

## Method

| Item | Conditions |
|---|---|
| AS-IS | Stock DuckDB `bdceff3c1f`, `duckdb-baseline.exe`. Equivalent reference SQL stands in for unsupported syntax. |
| TO-BE | Compatibility build `6255c6b180`, `duckdb.exe`. Oracle syntax or the same SQL as the baseline. |
| Machine | AMD Ryzen 7 5800X, 8 cores, 16 threads, 32 GiB RAM, Windows x64, local CLI |
| Settings | 8 threads, 6 GB memory limit, UTC, insertion order preserved, sequential execution |
| Storage | Both sides read the same database created by the baseline. Loads used temporary tables. File generation and startup were excluded. |
| Runs | One warm-up per SQL statement and three measurements per side. AS-IS ran first on odd trials and TO-BE on even trials. We reversed the order for 30 cases and added a further set for six. See H02 below for its batch protocol. |
| Statistics | Median of all valid samples per build. Delta = TO-BE − AS-IS. Change = (TO-BE ÷ AS-IS − 1) × 100 using unrounded times. Positive values indicate slower execution. |
| Controls | 18 pairs ran on the same executable. Profiling ran separately. |
| Coverage limits | No live Oracle server, exhaustive token or invalid-input coverage, deep graphs, concurrent workloads, cold caches or network access. |

Elapsed time includes parsing, planning, execution and small outputs, including any aggregation or hashing for verification. P01–P03 exclude PREPARE. F05–F07 include temporary table creation, loading and verification.

## Data and checks

- The fact table `f` has 30,000,000 unique IDs from 1 to 30,000,000, summing to 450,000,015,000,000. It covers 1,000 groups, 80 periods, integers and decimals in the range 0–96, text, second-resolution timestamps and date strings. NULL counts were 4,285,714 for `x` and 2,307,692 for `s`.
- Dates span 2000–2019 and days 1–27, with month ends covered separately. Some reference expressions are equivalent only on these inputs. Production data may differ in compression, distribution and ties.
- `org` holds three million ten-node trees. H01 visited 30M nodes with a LEVEL sum of 75M and depth up to 3. H02 links the last child back to the root. Each batch includes 700,000 leaves and 100,000 cycle flags. Checksums cover ordering, parent, root, path and flags.
- The 30M-row CSV and Parquet files each contain 2,727,272 NULLs, 3,896,104 zero-length strings and 4,675,326 single spaces. Default CSV parsing includes quoted empty fields in its 6,623,376 NULLs. `allow_quoted_nulls=false` and Parquet preserve zero-length strings. F04 and F07 map them explicitly.

## Five candidates for optimization

Eight of the ten relative slowdowns fall into five groups. Priority reflects avoidable work, how precisely the inputs can be identified and the absolute time difference. **All times precede the changes described below.**

| Priority | Feature and case | AS-IS → TO-BE | Risk | Proposal |
|---|---|---:|---|---|
| 1 | Korean and English weekdays M11, M18 | 124.72 → 242.34 ms / 107.83 → 256.59 ms | Low | Return a preformatted name for a standalone weekday. |
| 2 | Date differences I11, I15 | 84.22 → 210.07 ms / 141.79 → 214.97 ms | Medium | Decompose constant dates once per vector and avoid time conversions for DATE. |
| 3 | Date WIDTH_BUCKET R09 | 32.46 → 74.92 ms | Low to medium | Calculate with integral days when all three inputs are DATE. |
| 4 | NUMTOYMINTERVAL I07, I16 | 59.68 → 91.56 ms / 125.92 → 157.89 ms | Low | Check integer ranges and compute months for constant units. |
| 5 | Hypothetical CUME_DIST R04 | 10.47 → 25.93 ms | Low | Use one inclusive comparison for a single integer key, a non-NULL constant and NULLS LAST. |

### 1. Standalone weekdays in TO_CHAR

- M11 added 117.62 ms and M18 added 148.77 ms over a lookup of seven fixed names. English also slowed down. Against `strftime('%A')` in M10, TO-BE was 23.4% faster. These data give no reason to blame Korean text.
- After measurement, [PrintDate](../../../src/function/oracle_format.cpp#L756) began returning preformatted names for a lone `DAY` or `DY`. The day count determines the weekday directly. Language, case and padding are resolved in advance, avoiding calendar decomposition and string assembly. `D` and mixed masks retain their existing behavior.
- [Regression tests](../test/sql/oracle_formats.test) record expectations from the old executable. Verify them on the new build and repeat M10, M11 and M18.
- Check English capitalization, Korean, FM padding, midnight after time zone conversion, negative epochs, infinite date errors and NULL. Hard-coded names or substitutions in mixed masks can break formatting.

### 2. (a − b) YEAR TO MONTH

- I11 returned only a month count in AS-IS. I15 also constructed an INTERVAL and extracted years and months on the reference side. A 73.19 ms gap (51.6%) remained. Comparing both expressions on the compatibility executable gave 46.7%.
- The original profile included `__ora_between_ym(CAST(d AS TIMESTAMP), constant, 9, 6)`. After measurement, [YearMonthDifference](../../../src/function/oracle_datetime.cpp#L398) began reading day counts directly for two DuckDB DATE inputs. It subtracts `year × 12 + month` values and reuses a constant operand from the first row in each vector where both inputs are valid.
- The original executable agreed with integer arithmetic for all 5,373,081 dates from 4712 BC to AD 9999 against 2000-01-01 in both directions. Repeat [tests](../test/sql/oracle_datetime.test), I11 and I15 after rebuilding. Measure the additional checks that preserve cast errors for two nullable columns.
- A general `date_diff` rewrite would change the return type and overflow errors. Preserve negative months, year transitions, NULL, constant error timing, year bounds and leading precision. Keep second-based differences separate.

### 3. WIDTH_BUCKET with dates

- R09 included `CAST(d AS TIMESTAMP)`. [ResolveBucket](../oracle_analytics.cpp#L301) used microseconds for dates. Statistics removed out-of-range branches in AS-IS. R13 converted dates into day offsets before calling the integer overload, taking 31.77 ms on TO-BE. That measurement applies to the control SQL alone.
- For three DATE inputs, consider widening internal day counts and reusing the integer bucket calculation. Preserve TIMESTAMP, ORACLE_DATE, time zone and mixed inputs because truncation can move values across boundaries.
- Cover both directions, inclusive start, exclusive end, buckets 0 and n+1, equal-bound errors, infinities, negative dates, overflow and NULL. Leave R07 and R08 unchanged.

### 4. NUMTOYMINTERVAL with integers

- I07 used `numtoyminterval(CAST(v AS DOUBLE), 'MONTH')`. Hashing the interval directly in I16 left a 31.97 ms gap. [NumberToInterval](../../../src/function/oracle_interval.cpp#L171) already resolved constant units once per vector.
- After measurement, the binder began selecting [WholeYearMonth](../../../src/function/oracle_interval.cpp#L45) for integers and fixed unit strings. It checks ±2,147,483,647 months or ±178,956,970 years before calculating months. Fractional rounding, variable units, invalid units and NULL units keep their original handling.
- On the original executable, 103,370 rows across ten integer types agreed with intervals made from integer months for both units. Verify errors and plans in [regression tests](../test/sql/oracle_datetime.test) after rebuilding and repeat I07 and I16.

### 5. Hypothetical CUME_DIST

- [HypotheticalRank](../../../src/parser/peg/transformer/oracle_analytics.hpp#L93) includes preceding rows and ties. R04 used `x < 42 OR x IS NOT DISTINCT FROM 42`. Giving both sides this filter in R12 closed the gap at 28.12 → 26.29 ms. R04 on one executable took 8.91 → 25.62 ms.
- After measurement, the [binder](../../../src/planner/binder/expression/oracle_cast.cpp#L118) began recognizing `count_star` filters over a single integer key with a non-NULL integer constant and `NULLS LAST`. Identical operands and casts with a nonvolatile key allow `x <= 42` ascending or `x >= 42` descending. The same rule applies to manually written filters. NULL keys stay excluded and the hypothetical row counts once in each of the numerator and denominator.
- The original executable agreed with a single comparison in both directions across 530 groups with ties and NULLs in ten integer types. Verify plans and exceptions in [tests](../test/sql/oracle_analytics.test) and repeat R04 and R12.

## Reference expressions and storage

| ID | Observation | Option that preserves behavior | Risks |
|---|---|---|---|
| D11, D18 | MONTHS_BETWEEN added 133.8% over counting month boundaries and days. D18 with a January 31 reference and month-end checks was 15.8% faster. The reference dates also differed. | [MonthsBetween](../../../src/function/oracle_datetime.cpp#L159) could reuse calendar and month-end details for a constant date. Verify two-column inputs separately. | D11 omits rules for 31-day fractional months, equal days, two month ends and times of day. |
| D17, D19 | With midnight values, subtracting 4-byte DATE and 8-byte TIMESTAMP_S took 9.75 → 20.13 ms. D19 with seconds on both sides took 55.06 → 19.82 ms. | Use DATE only for columns proven to contain dates alone. ORACLE_DATE aliases TIMESTAMP_S. | Reducing precision discards time and fractional days. Preserve existing files and return types. |

## Expensive work on both sides

| Cases | Interpretation | Options and risks |
|---|---|---|
| H01, H02 hierarchies | Depth with cycle detection took 1.18 → 1.25 s. The complex path took 9.08 → 9.99 s across 30 batches, up 8.5% and 11.5% in two sets. | **Medium to high.** Consider reducing the last source join in [hierarchy translation](../../../src/parser/oracle_hierarchy.cpp#L355) for narrow integer keys. H02 had an extra hash join and window in batch one. Carrying extra columns grows recursive state. Leaf and cycle checks depend on each path. A global visited set, skipping cycle checks or dropping sibling order changes results. |
| W01–W08, N05 windows | TO-BE took 1.16–1.28 s, mostly WINDOW in W07. W08 with the second value FROM LAST was 7.9% faster. | **Low.** Combine matching partitions, orders and frames in one SELECT and check sort sharing in EXPLAIN. Reversing ORDER BY in place of [reverse frame traversal](../../../src/function/window/window_value_function.cpp#L1299) may change cumulative frames. |
| A07, A09, A10 LISTAGG | Ordered aggregation took 1.15–1.17 s. A09 took 0.74 s with up to 32 rows per partition. Output lengths differ. | **Medium.** Project only needed columns. Group only if repeated output per row is unnecessary. Preserve sort keys, duplicates, delimiters, NULL and required cardinality. |
| M09 ISO year and week | Both sides took similar time at 581.33 → 575.99 ms. [Formatting](../../../src/function/oracle_format.cpp#L756) extracts each component separately. | **Low to medium.** Profile joint extraction. Test ISO years across calendar boundaries, week 53, FM and width. |
| F05 CSV loading | 528.11 → 549.39 ms, similar to F02 at +4.0%. Parquet F06 took 203.11 ms. | **Low.** Reuse loaded tables. Normalize only selected columns because empty fields can differ between formats. |

**Other observations**

- MINUS ALL in S05 took 497.66 ms. Both builds used two windows and a hash join to preserve multiplicity. MINUS would change the result.
- B04 text aliases and D01 date addition took 14.8% and 19.5% longer across builds. Both differences fell to 0.7% on one executable. D01 used identical SQL. A persistent regression remains unproven.
- J05 rose 20.9% initially and 7.4% overall. Both builds used TOP_N. M04 with RR varied across sets at +4.9%, +34.9% and +7.8%. Its century depends on the current year.
- A04 SUM KEEP took 931.59 → 55.75 ms, 94.0% less than ranking ties in a window and filtering. A05 and A06 saved 88.4% and 85.6%. The comparison is specific to those expressions.

### Profile evidence

Each of 24 cases ran once more on each side. The table sums operator times by name. Parallel execution can put totals above elapsed time. Peak buffers represent only part of process memory. All 48 profiles reported zero spill bytes. H02 covers the first million-row batch.

| ID | Operator | AS-IS → TO-BE cumulative ms | Peak buffer MiB | Observation |
|---|---|---:|---:|---|
| R04 | UNGROUPED_AGGREGATE | 60 → 177 | 100 → 100 | Single comparison and OR filter |
| R09 | PROJECTION | 185 → 538 | 63 → 62 | DATE to TIMESTAMP conversion |
| M11 | PROJECTION | 714 → 1,611 | 63 → 63 | Fixed weekday lookup and general formatting |
| I11 | PROJECTION | 610 → 1,596 | 62 → 63 | Month difference and INTERVAL return |
| I07 | PROJECTION | 396 → 712 | 39 → 39 | Integer cast to DOUBLE |
| A07 | HASH_GROUP_BY | 8,499 → 8,737 | 1,278 → 1,288 | Ordered string aggregation |
| W07 | WINDOW | 8,881 → 9,027 | 968 → 945 | Partition sorting and value search |
| H02 | HASH_JOIN | 280 → 339 | 656 → 992 | 5 → 6 hash joins |

### Validation plan

1. Change one of the five paths at a time. Retain current behavior when a type or constant cannot be established.
2. Verify values, types, NULLs, failing inputs and errors. Cover unaffected syntax and the standard DuckDB build.
3. Alternate the current and modified commits on identical data. Compare medians, individual samples, peak buffers and temporary storage for targets and controls. The measured baseline gap does not predict future savings.

## Full results

Times are in ms. 30M means 30 million input or generated rows. Arrows show row counts before and after limits. S01–S05 use 15M per side. J01, J02 and J07 join 30M facts to 900 dimension rows. Filters and LIMIT can reduce scans. B10 and B11 may evaluate DUAL and current time as constants.

H02 warmed the first batch once on each build, then summed 30 one-million-row batches in two sets with reversed order. Independent trees bounded memory, so this excludes a single global sort over 30M rows. Other run counts are per build. Relative and Long refer to the two review thresholds.

### B · Types and NULLs

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| B01 | Integer scan and aggregation | 30M | 6 | 10.75 | 9.09 | -1.66 | -15.4% | · |
| B02 | GROUP BY control | 30M | 6 | 22.91 | 21.93 | -0.98 | -4.3% | · |
| B03 | NUMBER(p), NUMBER(p,s) | 30M | 3 | 27.68 | 29.33 | +1.65 | +6.0% | · |
| B04 | VARCHAR2, NVARCHAR2 | 30M | 9 | 60.12 | 69.01 | +8.89 | +14.8% | · |
| B05 | BINARY_FLOAT, BINARY_DOUBLE | 30M | 6 | 31.54 | 27.65 | -3.88 | -12.3% | · |
| B06 | NVL with a numeric string | 30M | 3 | 19.56 | 19.12 | -0.44 | -2.2% | · |
| B07 | NVL2 NULL branch | 30M | 3 | 22.16 | 22.56 | +0.40 | +1.8% | · |
| B08 | DECODE with equal NULLs | 30M | 3 | 33.43 | 33.21 | -0.21 | -0.6% | · |
| B09 | NVL with character precedence | 30M | 3 | 91.12 | 94.66 | +3.54 | +3.9% | · |
| B10 | DUAL with a constant | 30M | 6 | 21.94 | 25.55 | +3.61 | +16.5% | · |
| B11 | SYSDATE, CURRENT_DATE, SYSTIMESTAMP | 30M | 6 | 7.33 | 8.39 | +1.07 | +14.6% | · |

### C · Strings and implicit conversions

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| C01 | Arithmetic with numeric strings | 30M | 3 | 25.52 | 25.55 | +0.03 | +0.1% | · |
| C02 | Comparisons, IN and BETWEEN | 30M | 3 | 46.73 | 47.85 | +1.12 | +2.4% | · |
| C03 | Concatenation with one NULL | 30M | 3 | 166.96 | 131.87 | -35.09 | -21.0% | · |
| C04 | Concatenation with a number | 30M | 3 | 186.81 | 167.16 | -19.65 | -10.5% | · |
| C05 | CONCAT with two nullable operands | 30M | 3 | 225.55 | 170.32 | -55.22 | -24.5% | · |
| C06 | TRIM with empty results mapped to NULL | 30M | 3 | 97.26 | 35.35 | -61.91 | -63.7% | · |
| C07 | LTRIM, RTRIM | 30M | 3 | 135.74 | 68.71 | -67.03 | -49.4% | · |
| C08 | SUBSTR with zero length | 30M | 3 | 99.64 | 38.81 | -60.84 | -61.1% | · |
| C09 | REPLACE substitution | 30M | 3 | 36.34 | 37.32 | +0.98 | +2.7% | · |
| C10 | REPLACE deletion | 30M | 3 | 97.23 | 39.53 | -57.71 | -59.3% | · |
| C11 | Empty literals, spaces and NULLs | 30M | 3 | 48.05 | 48.84 | +0.79 | +1.6% | · |
| C12 | Implicit numeric conversion in NVL2 | 30M | 3 | 31.76 | 32.08 | +0.33 | +1.0% | · |

### S · Set operations

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| S01 | UNION ALL | 30M | 3 | 29.82 | 28.50 | -1.32 | -4.4% | · |
| S02 | UNION | 30M | 3 | 37.42 | 35.91 | -1.51 | -4.0% | · |
| S03 | INTERSECT | 30M | 3 | 72.25 | 73.65 | +1.40 | +1.9% | · |
| S04 | MINUS | 30M | 3 | 73.27 | 68.88 | -4.39 | -6.0% | · |
| S05 | MINUS ALL | 30M | 3 | 504.99 | 497.66 | -7.33 | -1.5% | · |
| S06 | UNION ALL with empty text | 30M+1 | 6 | 7.41 | 8.26 | +0.85 | +11.4% | · |
| S07 | EXCEPT with matching types | 30M | 3 | 33.63 | 32.52 | -1.10 | -3.3% | · |

### J · Joins and row numbers

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| J01 | (+) outer join with a predicate | 30M | 3 | 39.49 | 35.02 | -4.47 | -11.3% | · |
| J02 | Reversed and chained (+) outer joins | 30M | 3 | 70.07 | 64.28 | -5.80 | -8.3% | · |
| J03 | ROWNUM projection | 30M | 3 | 14.08 | 13.88 | -0.20 | -1.4% | · |
| J04 | ROWNUM limit | 30M→3M | 3 | 2.77 | 2.84 | +0.07 | +2.5% | · |
| J05 | ROWNUM top 100 after sorting | 30M→100 | 9 | 35.50 | 38.13 | +2.63 | +7.4% | · |
| J06 | DUAL CONNECT BY LEVEL | 30M | 3 | 130.66 | 133.61 | +2.95 | +2.3% | · |
| J07 | (+) with an inline view | 30M | 3 | 35.56 | 33.58 | -1.98 | -5.6% | · |

### P · Prepared statements, recursive CTEs and short-circuit evaluation

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| P01 | NVL with a bound empty string | 30M | 3 | 35.37 | 35.62 | +0.25 | +0.7% | · |
| P02 | ROWNUM with a bound limit | 30M→3M | 3 | 3.08 | 2.92 | -0.16 | -5.3% | · |
| P03 | CONNECT BY LEVEL with a bound limit | 30M | 3 | 65.02 | 66.80 | +1.78 | +2.7% | · |
| P04 | Recursive CTE with an empty string anchor | 10M→30M | 3 | 22.61 | 21.53 | -1.09 | -4.8% | · |
| P05 | NVL2 short-circuit evaluation | 30M | 3 | 15.76 | 12.80 | -2.96 | -18.8% | · |

### H · Hierarchies

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| H01 | CONNECT BY PRIOR with cycle detection | 30M | 3 | 1,176.43 | 1,247.90 | +71.48 | +6.1% | Long |
| H02 | NOCYCLE with root, parent, path, leaf and cycle flags and sibling order | 1M×30 | 2 | 9,080.09 | 9,991.48 | +911.39 | +10.0% | Long |

### F · CSV and Parquet

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| F01 | Empty strings in Parquet | 30M | 3 | 40.48 | 42.76 | +2.28 | +5.6% | · |
| F02 | CSV default NULL handling | 30M | 3 | 389.97 | 405.40 | +15.43 | +4.0% | · |
| F03 | CSV preserving quoted empty fields | 30M | 3 | 392.28 | 395.03 | +2.75 | +0.7% | · |
| F04 | Explicit NULL normalization in Parquet | 30M | 3 | 49.74 | 49.95 | +0.21 | +0.4% | · |
| F05 | COPY FROM CSV | 30M | 3 | 528.11 | 549.39 | +21.28 | +4.0% | Long |
| F06 | COPY FROM PARQUET | 30M | 3 | 221.10 | 203.11 | -17.99 | -8.1% | · |
| F07 | INSERT with file input normalization | 30M | 3 | 209.20 | 208.60 | -0.61 | -0.3% | · |

### D · Dates and calendars

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| D01 | DATE plus an integer | 30M | 9 | 38.90 | 46.49 | +7.59 | +19.5% | · |
| D02 | DATE − DATE | 30M | 3 | 9.39 | 9.07 | -0.33 | -3.5% | · |
| D03 | Adding fractional days from text | 30M | 3 | 141.08 | 75.76 | -65.32 | -46.3% | · |
| D04 | TIMESTAMP minus fractional days | 30M | 3 | 127.52 | 84.98 | -42.54 | -33.4% | · |
| D05 | DATE difference including time of day | 30M | 3 | 118.30 | 85.91 | -32.39 | -27.4% | · |
| D06 | CAST AS DATE with second precision | 30M | 3 | 103.23 | 96.63 | -6.60 | -6.4% | · |
| D07 | ADD_MONTHS | 30M | 3 | 202.69 | 168.20 | -34.48 | -17.0% | · |
| D08 | ADD_MONTHS at month end | 30M | 3 | 276.65 | 252.24 | -24.41 | -8.8% | · |
| D09 | LAST_DAY preserving time of day | 30M | 3 | 293.72 | 163.65 | -130.07 | -44.3% | · |
| D10 | NEXT_DAY | 30M | 3 | 169.78 | 152.53 | -17.25 | -10.2% | · |
| D11 | Fractional MONTHS_BETWEEN | 30M | 6 | 92.43 | 216.11 | +123.68 | +133.8% | Relative |
| D12 | TRUNC to month | 30M | 3 | 184.20 | 173.12 | -11.08 | -6.0% | · |
| D13 | TRUNC to ISO week | 30M | 6 | 116.06 | 125.43 | +9.37 | +8.1% | · |
| D14 | ROUND to day | 30M | 3 | 139.37 | 112.06 | -27.31 | -19.6% | · |
| D15 | ROUND to month | 30M | 3 | 271.67 | 217.96 | -53.71 | -19.8% | · |
| D16 | Numeric TRUNC | 30M | 3 | 17.96 | 15.89 | -2.07 | -11.5% | · |
| D17 | ORACLE_DATE against date-only storage | 30M | 9 | 9.75 | 20.13 | +10.38 | +106.5% | Relative |
| D18 | MONTHS_BETWEEN with month-end rules | 30M | 6 | 254.15 | 213.96 | -40.19 | -15.8% | · |
| D19 | ORACLE_DATE with matching second precision | 30M | 6 | 55.06 | 19.82 | -35.23 | -64.0% | · |
| D20 | ORACLE_DATE filter at second precision | 30M | 3 | 15.43 | 15.96 | +0.53 | +3.5% | · |
| D21 | Days plus DATE | 30M | 3 | 145.63 | 75.61 | -70.02 | -48.1% | · |

### I · INTERVAL

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| I01 | DATE + HOUR | 30M | 3 | 179.98 | 113.45 | -66.53 | -37.0% | · |
| I02 | TIMESTAMP + DAY | 30M | 3 | 108.72 | 109.03 | +0.31 | +0.3% | · |
| I03 | TIMESTAMP + MONTH | 30M | 3 | 179.44 | 158.85 | -20.60 | -11.5% | · |
| I04 | YEAR TO MONTH literal | 30M | 3 | 199.00 | 181.68 | -17.32 | -8.7% | · |
| I05 | DAY TO SECOND literal | 30M | 3 | 114.36 | 108.55 | -5.81 | -5.1% | · |
| I06 | NUMTODSINTERVAL | 30M | 3 | 72.90 | 63.29 | -9.62 | -13.2% | · |
| I07 | NUMTOYMINTERVAL | 30M | 6 | 59.68 | 91.56 | +31.88 | +53.4% | Relative |
| I08 | INTERVAL multiplication | 30M | 3 | 86.91 | 65.93 | -20.98 | -24.1% | · |
| I09 | INTERVAL addition and division | 30M | 3 | 219.16 | 208.45 | -10.70 | -4.9% | · |
| I10 | DAY TO SECOND difference | 30M | 6 | 113.95 | 121.09 | +7.15 | +6.3% | · |
| I11 | YEAR TO MONTH difference | 30M | 6 | 84.22 | 210.07 | +125.85 | +149.4% | Relative |
| I12 | TO_DSINTERVAL with variable text | 30M | 3 | 689.93 | 428.32 | -261.61 | -37.9% | · |
| I13 | TO_YMINTERVAL · ISO | 30M | 3 | 648.28 | 418.56 | -229.72 | -35.4% | · |
| I14 | TIMESTAMP WITH TIME ZONE plus INTERVAL | 30M | 3 | 938.14 | 473.75 | -464.39 | -49.5% | · |
| I15 | YEAR TO MONTH with INTERVAL construction on both sides | 30M | 6 | 141.79 | 214.97 | +73.19 | +51.6% | Relative |
| I16 | NUMTOYMINTERVAL construction only | 30M | 6 | 125.92 | 157.89 | +31.97 | +25.4% | Relative |
| I17 | INTERVAL − INTERVAL | 30M | 3 | 112.09 | 106.81 | -5.28 | -4.7% | · |
| I18 | Year-month and day-time intervals from text | 30M | 3 | 240.42 | 229.28 | -11.15 | -4.6% | · |

### M · Date and numeric formatting

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| M01 | TO_DATE · YYYYMMDD | 30M | 3 | 221.87 | 138.91 | -82.96 | -37.4% | · |
| M02 | TO_DATE · YYYY-MM-DD | 30M | 3 | 234.87 | 140.00 | -94.87 | -40.4% | · |
| M03 | TO_DATE · YYYY-MM-DD HH24:MI:SS | 30M | 3 | 415.82 | 253.75 | -162.07 | -39.0% | · |
| M04 | TO_DATE · RRMMDD | 30M | 9 | 219.58 | 235.15 | +15.57 | +7.1% | · |
| M05 | TO_DATE · FXYYYY-MM-DD | 30M | 6 | 227.93 | 244.57 | +16.64 | +7.3% | · |
| M06 | TO_TIMESTAMP | 30M | 3 | 397.18 | 399.99 | +2.81 | +0.7% | · |
| M07 | TO_CHAR · YYYYMMDD | 30M | 3 | 319.76 | 226.48 | -93.28 | -29.2% | · |
| M08 | TO_CHAR date and time | 30M | 3 | 413.13 | 215.01 | -198.12 | -48.0% | · |
| M09 | TO_CHAR ISO week | 30M | 3 | 581.33 | 575.99 | -5.34 | -0.9% | Long |
| M10 | TO_CHAR · FMDay | 30M | 3 | 334.12 | 255.86 | -78.26 | -23.4% | · |
| M11 | TO_CHAR Korean weekday | 30M | 6 | 124.72 | 242.34 | +117.62 | +94.3% | Relative |
| M12 | TO_CHAR thousands separators | 30M | 3 | 877.09 | 337.31 | -539.79 | -61.5% | · |
| M13 | TO_CHAR with NLS numeric characters | 30M | 3 | 937.13 | 182.74 | -754.39 | -80.5% | · |
| M14 | TO_CHAR FF3 and fixed text | 30M | 3 | 442.23 | 437.67 | -4.55 | -1.0% | · |
| M15 | TO_DATE default conversion | 30M | 3 | 274.31 | 266.77 | -7.54 | -2.8% | · |
| M16 | TO_CHAR default conversion | 30M | 3 | 112.78 | 113.37 | +0.59 | +0.5% | · |
| M17 | TRUNC with precision supplied as text | 30M | 3 | 14.34 | 13.67 | -0.67 | -4.7% | · |
| M18 | TO_CHAR against an English weekday lookup | 30M | 6 | 107.83 | 256.59 | +148.77 | +138.0% | Relative |

### A · Analytic aggregates and percentiles

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| A01 | RATIO_TO_REPORT | 30M | 3 | 91.03 | 88.29 | -2.74 | -3.0% | · |
| A02 | MAX KEEP with ties | 30M | 3 | 139.84 | 139.46 | -0.38 | -0.3% | · |
| A03 | MIN KEEP with ties | 30M | 3 | 135.61 | 134.62 | -0.98 | -0.7% | · |
| A04 | SUM KEEP with ties | 30M | 3 | 931.59 | 55.75 | -875.84 | -94.0% | · |
| A05 | COUNT, AVG, STDDEV, VARIANCE KEEP | 30M | 3 | 926.66 | 107.10 | -819.56 | -88.4% | · |
| A06 | KEEP OVER partition total | 30M | 3 | 668.04 | 96.18 | -571.86 | -85.6% | · |
| A07 | Ordered LISTAGG | 30M | 3 | 1,144.57 | 1,167.97 | +23.40 | +2.0% | Long |
| A08 | LISTAGG DISTINCT | 30M | 3 | 94.41 | 79.84 | -14.56 | -15.4% | · |
| A09 | LISTAGG OVER without a delimiter | 30M | 3 | 1,053.32 | 735.93 | -317.39 | -30.1% | Long |
| A10 | LISTAGG with an empty delimiter | 30M | 3 | 1,173.49 | 1,151.91 | -21.58 | -1.8% | Long |
| A11 | PERCENTILE_CONT OVER | 30M | 3 | 235.84 | 241.12 | +5.27 | +2.2% | · |
| A12 | PERCENTILE_DISC OVER · DESC | 30M | 3 | 217.77 | 219.31 | +1.54 | +0.7% | · |

### W · Window functions

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| W01 | LAG IGNORE NULLS | 30M | 3 | 1,231.67 | 1,224.77 | -6.91 | -0.6% | Long |
| W02 | LEAD IGNORE NULLS | 30M | 3 | 1,214.26 | 1,199.42 | -14.85 | -1.2% | Long |
| W03 | FIRST_VALUE IGNORE NULLS | 30M | 3 | 1,208.75 | 1,159.72 | -49.03 | -4.1% | Long |
| W04 | LAST_VALUE IGNORE NULLS | 30M | 3 | 1,186.08 | 1,179.48 | -6.60 | -0.6% | Long |
| W05 | NTH_VALUE IGNORE NULLS | 30M | 3 | 1,260.78 | 1,206.95 | -53.83 | -4.3% | Long |
| W06 | NTH_VALUE FROM FIRST · RESPECT NULLS | 30M | 3 | 1,227.41 | 1,196.63 | -30.78 | -2.5% | Long |
| W07 | NTH_VALUE FROM LAST · 1 | 30M | 3 | 1,179.61 | 1,226.99 | +47.38 | +4.0% | Long |
| W08 | NTH_VALUE FROM LAST · 2 | 30M | 3 | 1,336.63 | 1,231.27 | -105.36 | -7.9% | Long |

### R · Hypothetical ranks, variance and buckets

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| R01 | Hypothetical RANK | 30M | 3 | 12.05 | 10.85 | -1.20 | -10.0% | · |
| R02 | Hypothetical DENSE_RANK | 30M | 3 | 20.85 | 19.29 | -1.56 | -7.5% | · |
| R03 | Hypothetical PERCENT_RANK | 30M | 3 | 12.27 | 8.94 | -3.33 | -27.1% | · |
| R04 | Hypothetical CUME_DIST | 30M | 6 | 10.47 | 25.93 | +15.45 | +147.5% | Relative |
| R05 | Hypothetical DENSE_RANK with multiple keys | 30M | 3 | 71.71 | 71.71 | +0.00 | +0.0% | · |
| R06 | STDDEV, VARIANCE | 30M | 6 | 52.93 | 54.04 | +1.11 | +2.1% | · |
| R07 | WIDTH_BUCKET with integers | 30M | 3 | 40.15 | 28.91 | -11.24 | -28.0% | · |
| R08 | WIDTH_BUCKET with descending decimals | 30M | 3 | 46.35 | 36.59 | -9.76 | -21.1% | · |
| R09 | WIDTH_BUCKET with dates | 30M | 6 | 32.46 | 74.92 | +42.46 | +130.8% | Relative |
| R10 | WIDTH_BUCKET with numeric strings | 30M | 3 | 40.57 | 32.01 | -8.56 | -21.1% | · |
| R11 | STDDEV and VARIANCE for small groups including singletons | 30M | 9 | 164.89 | 171.81 | +6.91 | +4.2% | · |
| R12 | CUME_DIST with an expanded control expression | 30M | 6 | 28.12 | 26.29 | -1.83 | -6.5% | · |
| R13 | WIDTH_BUCKET with dates expressed as day offsets | 30M | 6 | 32.60 | 31.77 | -0.83 | -2.6% | · |

### N · Native DuckDB controls

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| N01 | ROLLUP, GROUPING_ID | 30M | 3 | 158.89 | 157.22 | -1.67 | -1.0% | · |
| N02 | CUBE subtotals across dimensions | 30M | 3 | 154.69 | 159.22 | +4.53 | +2.9% | · |
| N03 | PIVOT | 30M | 3 | 44.95 | 48.78 | +3.83 | +8.5% | · |
| N04 | MEDIAN | 30M | 3 | 132.94 | 124.96 | -7.98 | -6.0% | · |
| N05 | NTILE, ROW_NUMBER, RANK, DENSE_RANK | 30M | 3 | 1,263.99 | 1,276.43 | +12.44 | +1.0% | Long |
| N06 | REGEXP_MATCHES, REGEXP_REPLACE, REGEXP_EXTRACT | 30M | 3 | 79.83 | 80.36 | +0.53 | +0.7% | · |
| N07 | GROUPING SETS | 30M | 3 | 45.42 | 44.95 | -0.47 | -1.0% | · |

## Additional join tests

Run [J08–J30 and the fixture generator](scale30m_joins.py) with `--joins`. The [rerun report](BENCHMARK_30M_RERUN.md) contains measurements for these 23 pairs.

| Type | ID | Test |
|---|---|---|
| Inner joins | J08–J13 | Increase from two to seven tables, comparing ANSI `JOIN ON` with comma joins and `WHERE`. |
| Outer joins | J14–J17 | Compare `LEFT JOIN` with `(+)` for three independent joins, a seven-table chain and a compound predicate referencing two prior tables. J17 controls for a three-table FULL OUTER JOIN. |
| Hierarchy, cross join and aggregation | J18–J19 | J18 crosses 12 months generated by CONNECT BY LEVEL with 30M rows and aggregates to 120 groups. J19 crosses 30M CONNECT BY PRIOR nodes with three codes and aggregates to nine groups. References use `range` and a recursive CTE respectively. |
| Subqueries | J20–J22 | Compare nested IN with two SEMI joins, and a correlated per-code average with a preaggregated join. J22 controls for an inline view with GROUP BY and HAVING. |
| Small code lookups | J23–J24 | Compare a scalar lookup on 900 codes. J24 compares two LEFT JOINs with two scalar subqueries, supplying defaults for missing codes and NULLs. |
| Large WITH clauses | J25–J27 | J25 uses two SEMI and two ANTI joins. J26 spans seven tables with three of each in two stages. J27 uses two of each with duplicate and NULL codes. Targets use EXISTS, NOT EXISTS or IN. |
| Range joins | J28–J30 | J28 and J29 use ten ranges to encourage a merge join. J29 covers overlaps and gaps with `BETWEEN x.a(+) AND x.b(+)`. J30 checks the chosen join operator with 30M rows on each side. |

- Physical tables `j1` through `j7` hold 30M rows each, totaling 210M. Each `next_id` is a distinct permutation of the full key set. Inner joins match once per row. Outer filters produce NULLs in later tables.
- J18 and J19 logically produce 360M and 90M rows before aggregation. J17, J22 and J23 use identical SQL. Other pairs can differ in plan as well as expression.
- Checks cover counts, sums, hash sums, preserved rows, matches per outer join stage, group counts and preaggregation row counts. They do not compare every output row.
- **Small checks.** All 23 pairs agreed on 30,000 rows per table with `bdceff3c1f` and `02e70a5a20`. J15 matched 16,268 of 30,000 rows in the final table. J27 retained 816 rows with NULL secondary codes among 12,188 survivors.

Run from the repository root. `--check` uses a temporary database without saving timings. Use `--create` once per fresh dataset.

```powershell
$bench = 'extension/oracle_compat/benchmark/scale30m.py'
python -X utf8 $bench --joins --check
python -X utf8 $bench --joins --create
python -X utf8 $bench --joins
python -X utf8 $bench --joins --export
```

The join database lives under `build/oracle/scale30m/joins/` with measurements and exports in `warm1/`. Use `--cases 'J13|J15|J26'` for seven-table tests. Options include `--same`, `--profile`, `--trial` and `--reps`. Export requires all 23 pairs.

## Reproduction

Prepare both executables relative to the repository root. We checked the local Release binaries directly. See the [build instructions](../README.md#build-and-run) for TO-BE. AS-IS predates the compatibility changes.

| Path | Version | SHA-256 |
|---|---|---|
| `build/oracle/duckdb-baseline.exe` | v2.1.0-dev98435 · bdceff3c1f | `B3942C3A2DE0ADC65891E9E5B54B583C9EABB0AEAA2C84BA9FE340F256873047` |
| `build/oracle/duckdb.exe` | v2.1.0-dev98441 · 6255c6b180 | `746006405ADBCE255739817083B7D1D9E1A2D85EC54CC290048CC3D7BB8D14BB` |

```powershell
$bench = 'extension/oracle_compat/benchmark/scale30m.py'
python -X utf8 $bench --create
python -X utf8 $bench
python -X utf8 $bench --trial 2 --cases 'B01|B02|B04|B05|B10|B11|S06|J05|D01|D11|D13|D17|D18|D19|I07|I10|I11|I15|I16|M04|M05|M11|M18|R04|R06|R09|R12|R13|H02|R11'
python -X utf8 $bench --trial 3 --cases 'M04|J05|B04|D01|R11|D17'
python -X utf8 $bench --same --cases 'J05|D11|D17|D18|I07|I11|I15|M11|R04|R09|R12|R13|B04|D01|R11|M04|I16|M18'
python -X utf8 $bench --profile --cases 'J05|D11|D17|I07|I11|I15|M09|M11|A07|S05|W07|R04|R09|H02|B04|D01|R11|H01|M04|M18|R12|R13|D18|I16'
python -X utf8 $bench --export
python build/oracle/test/unittest.py "extension/oracle_compat/test/sql/*.test" --workers 4
```

- Use `--create` once per dataset. It took 42.46 s and generated `facts.duckdb`, `text.csv` and `text.parquet` under `build/oracle/scale30m/`, totaling about 1.74 GB.
- Matching trial IDs, SQL, executable versions and repetition counts resume from saved JSON. Use another `--trial` or build directory for a fresh sample. H02 substitutes batch ID bounds for `@LO@` and `@HI@`.
- The procedure changed after this report. The current script warms both sides with a full run. H02 warms all 30 batches and measures `--reps` complete sets. New measurements go to `build/oracle/scale30m/warm1/`.
- `--export` reads local JSON and writes `build/oracle/scale30m/warm1/scale30m.csv`. The [archived CSV](scale30m.csv) holds the original results. `mode=run` compares builds and `mode=same` compares one binary. A denotes the reference and B the target. Each row includes both SQL statements, samples and shared checks. Profile JSON is stored separately in the same directory.
- All ten Oracle compatibility SQL test files passed under default settings at measurement time. They supplement error and boundary coverage. Only the listed cases were scaled to 30M. Unsupported FETCH WITH TIES and LISTAGG ON OVERFLOW were excluded.
