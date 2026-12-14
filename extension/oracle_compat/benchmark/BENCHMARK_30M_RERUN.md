# DuckDB Oracle compatibility benchmarks on 30 million rows · Full rerun

2026-12-14 · Windows x64 · `oracle-compat` · Existing executables · First full run discarded on each side

**All 171 pairs agreed on their verification values.** The 148 original pairs also matched their previous checks. The 23 additions cover multiple joins, hierarchies, subqueries, WITH clauses and range joins, using seven more tables of 30M rows each.

- **Cache and ordering.** Reversing run order changed the faster side in 12 of 31 identical-SQL pairs. TO-BE was faster in both orders for 14 pairs. Some identical statements bind to different functions.
- **Relative slowdowns.** Median TO-BE time increased by at least 20% and 10 ms in 12 pairs, namely J19, J25, J26, M18, I11, D11, M11, I15, R09, I16, I07 and R04.
- **Long runs.** TO-BE took at least 500 ms in 34 pairs. J19 led at 15.01 s. Both thresholds guide review priorities.
- **Joins.** Seven-table inner join J13 took 2,365.44 → 2,799.73 ms, outer chain J15 took 4,565.19 → 4,121.08 ms and multistage SEMI and ANTI join J26 took 463.81 → 823.13 ms.
- **Build scope.** Compatibility executable `02e70a5a20` predates the standalone weekday, DATE year-month difference, integer NUMTOYMINTERVAL and CUME_DIST filter optimizations, as well as REGEXP_COUNT. These measurements cannot establish gains from later changes.

[Samples, SQL and checks](scale30m_rerun.csv) · [Runner](scale30m.py) · [Join SQL](scale30m_joins.py) · [Original report](BENCHMARK_30M.md) · [Full results](#full-results) · [Reproduction](#reproduction)

## Method

| Item | Conditions |
|---|---|
| AS-IS | Stock DuckDB `bdceff3c1f`, `duckdb-baseline.exe`. Equivalent reference SQL stands in for unsupported syntax. |
| TO-BE | Compatibility build `02e70a5a20`, `duckdb.exe`, excluding subsequent source changes. |
| Machine | AMD Ryzen 7 5800X, 8 cores, 16 threads, 32 GiB RAM, Windows x64, local CLI |
| Settings | 8 threads, 6 GB memory limit, UTC, insertion order preserved, sequential execution |
| Warm-up | Discard the first complete run and its output. Then measure three runs on the same connection per side. |
| Order | AS-IS first on odd trials, TO-BE first on even trials. Reverse the order for 69 cases. Runs never overlap. |
| Statistics | Median of all valid samples per build. Delta = TO-BE − AS-IS. Change = (TO-BE ÷ AS-IS − 1) × 100 using unrounded times. Positive values indicate slower execution. |
| Controls | 28 pairs ran on the same executable. Separate profiles cover 40 cases. |
| Coverage limits | No live Oracle server, concurrent clients, network, cold caches or production distributions. |

Database startup is excluded. Timings include parsing, planning, execution and short outputs. P01–P03 drop the first EXECUTE. F05–F07 sum three statements. H02 now warms all 30 one-million-row batches before measuring three complete sets.

## Data and checks

- `facts.duckdb` uses the [original 30M-row distribution](BENCHMARK_30M.md#data-and-checks). IDs range from 1 to 30,000,000 and sum to 450,000,015,000,000.
- `org` holds three million ten-node trees. H01 visited 30M nodes with a LEVEL sum of 75M and depth up to 3. H02 links the last child back to the root. Each batch includes 700,000 leaves and 100,000 cycle flags. Checksums cover ordering, parent, root, path and flags.
- The 30M-row CSV and Parquet files each contain 2,727,272 NULLs, 3,896,104 zero-length strings and 4,675,326 single spaces. Default CSV parsing includes quoted empty fields in its 6,623,376 NULLs. `allow_quoted_nulls=false` and Parquet preserve zero-length strings. F04 and F07 map them explicitly.
- `joins.duckdb` holds seven physical tables of 30M rows each and 900 lookup codes. In each table `id` and `next_id` sum to 450,000,015,000,000 each. Distinct key permutations give one-to-one inner joins. Outer filters create deliberate misses.
- Counts, sums and hash sums had to agree between sides and remain stable across repeats. Matching checks give partial coverage of individual results.

## Identical SQL and execution order

Discarding the first run excludes initial reads and setup on that connection. OS caching, CPU temperature and frequency, thread scheduling and memory placement may still matter. Caches were left intact. Without cold timings we cannot isolate cache savings.

AB runs the baseline first and BA runs compatibility first. Percentages show the change in TO-BE time relative to AS-IS for each order. A sign change reverses the winner. One set per order gives limited evidence about causes.

| ID | Identical SQL | AB change | BA change | Combined | Observation |
|---|---|---:|---:|---:|---|
| A10 | LISTAGG with an empty delimiter | +1.4% | -0.7% | -0.3% | Winner reversed |
| B01 | Integer scan and aggregation | -4.9% | +5.5% | +0.3% | Winner reversed |
| B02 | GROUP BY control | -0.4% | +1.0% | +2.0% | Winner reversed |
| C04 | Concatenation with a number | -11.4% | -11.7% | -11.6% | TO-BE faster in both |
| C09 | REPLACE substitution | -3.2% | +6.3% | +2.3% | Winner reversed |
| D01 | DATE plus an integer | +8.6% | +8.8% | +8.7% | AS-IS faster in both |
| D02 | DATE − DATE | +0.2% | -11.5% | -7.8% | Winner reversed |
| D16 | Numeric TRUNC | -2.3% | -0.4% | -2.0% | TO-BE faster in both |
| F01 | Empty strings in Parquet | -5.9% | +10.5% | +0.1% | Winner reversed |
| F02 | CSV default NULL handling | +2.1% | +2.8% | +3.0% | AS-IS faster in both |
| F03 | CSV preserving quoted empty fields | +5.8% | +7.6% | +7.5% | AS-IS faster in both |
| F04 | Explicit NULL normalization in Parquet | -1.6% | -7.6% | +0.1% | TO-BE faster in both |
| F07 | INSERT with file input normalization | +2.2% | -0.4% | +1.5% | Winner reversed |
| I01 | DATE + HOUR | -29.7% | -32.5% | -31.4% | TO-BE faster in both |
| I02 | TIMESTAMP + DAY | +13.3% | +3.0% | +5.8% | AS-IS faster in both |
| I03 | TIMESTAMP + MONTH | -9.5% | -6.5% | -8.0% | TO-BE faster in both |
| I08 | INTERVAL multiplication | -25.8% | -26.9% | -23.3% | TO-BE faster in both |
| I09 | INTERVAL addition and division | -6.9% | -6.1% | -6.5% | TO-BE faster in both |
| I14 | TIMESTAMP WITH TIME ZONE plus INTERVAL | -57.9% | -49.4% | -52.2% | TO-BE faster in both |
| I17 | INTERVAL − INTERVAL | +0.5% | -5.6% | -1.8% | Winner reversed |
| J17 | FULL OUTER JOIN with unmatched rows on both sides | -2.6% | -4.4% | -5.3% | TO-BE faster in both |
| J22 | Inline view with GROUP BY and HAVING | +0.7% | -3.5% | -0.7% | Winner reversed |
| J23 | Single scalar code lookup | -3.3% | -7.8% | -5.0% | TO-BE faster in both |
| N01 | ROLLUP, GROUPING_ID | -1.9% | -5.7% | -2.5% | TO-BE faster in both |
| N02 | CUBE subtotals across dimensions | -2.5% | -11.3% | -5.6% | TO-BE faster in both |
| N03 | PIVOT | -1.8% | -0.7% | -2.0% | TO-BE faster in both |
| N04 | MEDIAN | +8.1% | +6.9% | +7.5% | AS-IS faster in both |
| N05 | NTILE, ROW_NUMBER, RANK, DENSE_RANK | -0.1% | -1.5% | -1.1% | TO-BE faster in both |
| N06 | REGEXP_MATCHES, REGEXP_REPLACE, REGEXP_EXTRACT | -0.4% | +1.2% | +0.6% | Winner reversed |
| N07 | GROUPING SETS | +7.6% | -7.2% | -1.5% | Winner reversed |
| S07 | EXCEPT with matching types | +0.4% | -0.4% | -0.0% | Winner reversed |

B01 changed from −4.9% to +5.5%. Three INTERVAL operations retained their direction across orders. I01 showed −29.7% and −32.5%, I08 −25.8% and −26.9%, and I14 −57.9% and −49.4%.

### Different execution paths for the same statement

Separate trials ran both expressions on the compatibility executable. Cases with identical SQL help estimate variability on one binary. These samples are excluded from the main table.

| ID | Cross-build medians | Same compatibility binary A → B | Same-binary change | Plan detail |
|---|---:|---:|---:|---|
| B01 | 8.04 → 8.07ms | 11.89 → 10.96ms | -7.8% | Integer scan and sum control |
| D01 | 37.07 → 40.29ms | 40.00 → 42.80ms | +7.0% | DATE plus integer days control |
| I01 | 132.77 → 91.13ms | 123.21 → 121.85ms | -1.1% | Dedicated function for adding fixed hours to DATE |
| I08 | 81.93 → 62.85ms | 59.22 → 60.09ms | +1.5% | Integer times one second via integer day-second arithmetic |
| I14 | 901.55 → 430.89ms | 442.20 → 434.46ms | -1.7% | Dedicated function for adding one day in UTC |
| J13 | 2,365.44 → 2,799.73ms | 2,789.59 → 2,910.64ms | +4.3% | ANSI and comma joins with the same predicates |
| C10 | 94.29 → 36.41ms | 36.51 → 38.55ms | +5.6% | Reference checks empty output using NULLIF after REPLACE |
| A04 | 887.36 → 45.74ms | 943.33 → 45.50ms | -95.2% | DENSE_RANK and grouping compared with SUM KEEP |
| J24 | 211.77 → 239.83ms | 214.75 → 220.62ms | +2.7% | Two LEFT JOINs and two scalar subqueries |
| J26 | 463.81 → 823.13ms | 462.22 → 655.10ms | +41.7% | Direct SEMI and ANTI joins and correlated EXISTS and NOT EXISTS |

I01 and I14 used `__ora_add_interval` and I08 used `__ora_whole_ds`. Stock DuckDB used addition or multiplication. The [compatibility binder](https://github.com/mjk0717/duckdb-oracle-compat/blob/02e70a5a20/src/planner/binder/expression/oracle_cast.cpp) and profiles confirm these paths. I14 ran in UTC. Calendar days can differ from 24 hours across daylight saving transitions.

## Join cases to investigate first

| ID | Timing | Possible change | Safeguard |
|---|---|---|---|
| J19 | 1,286.35 → 15,009.97 ms · 11.67× | Check whether the outer aggregate observes order. We separately verified aggregation by depth before crossing three codes. | Preserve depth-first output, sibling order, ROWNUM and path-dependent behavior wherever needed. |
| J25 | 389.94 → 751.41 ms · +92.7% | Inspect joins and groups generated by two correlated SEMI and two ANTI predicates. Same-binary change was +96.2%. | Simplify existence checks only when duplicates and NULL handling survive. |
| J26 | 463.81 → 823.13 ms · +77.5% | Inspect joins and groups generated by three correlated SEMI and three ANTI predicates. Same-binary change was +41.7%. | Simplify existence checks only when duplicates and NULL handling survive. |

These pairs target equal results with different SQL and plans. J19 uses known unique IDs in the reference and constructs row numbers and paths to identify physical rows in TO-BE. Parsing or caching alone cannot account for the difference.

## Additional join tests

The baseline generated the data. Both builds opened it read-only and checked row counts, ID ranges, ID and next-key sums and NULL code counts for all seven tables. One-to-one joins and duplicate-heavy membership tests represent different workloads. The tests omit large many-to-many expansions.

### Inner joins by table count

AS-IS uses JOIN ON. TO-BE uses a FROM list and WHERE predicates. The checksum includes all amount columns and the first table ID. Each step must yield 30M rows. Each extra table also adds a column to the hash.

| ID | Tables | Total input | AS-IS ms | TO-BE ms | Change | Incremental TO-BE ms |
|---|---:|---:|---:|---:|---:|---:|
| J08 | 2 | 60M | 413.13 | 445.83 | +7.9% | Baseline |
| J09 | 3 | 90M | 808.50 | 798.91 | -1.2% | +353.08 |
| J10 | 4 | 120M | 1,186.59 | 1,188.96 | +0.2% | +390.05 |
| J11 | 5 | 150M | 1,541.46 | 1,522.45 | -1.2% | +333.49 |
| J12 | 6 | 180M | 2,105.47 | 2,138.89 | +1.6% | +616.44 |
| J13 | 7 | 210M | 2,365.44 | 2,799.73 | +18.4% | +660.84 |

J13 showed seven table scans and six inner joins in both plans. AB rose 16.4% and BA 0.3%. Dividing medians pooled over six samples per build gives +18.4%. This can fall outside the two individual ratios because the calculation pools times before taking the ratio.

### Outer joins and unmatched rows

- J14 retained all 30M rows. The three independent optional tables matched 23,999,125, 14,999,944 and 3,002,304 rows.
- A missed match in J15 propagates NULL through later stages. Counts were 30,000,000 → 26,999,848 → 24,327,041 → 22,190,462 → 20,434,272 → 17,778,857 → 16,155,517. Selectivity and NULL distribution differ from J13 despite equal output counts.
- J16 matched 3,713,956 rows against both prior tables. J17 used identical SQL and two FULL OUTER JOINs to retain missing keys on both sides, returning 28,079,276 rows.

### Hierarchy, cross join and aggregation

- J18 generated 12 months with range and CONNECT BY LEVEL. Aggregating 360,000,000 cross-joined rows to 120 groups took 780.36 → 753.78 ms.
- J19 visited three million trees using a recursive CTE and CONNECT BY PRIOR. Crossing three codes and aggregating 90,000,000 rows to nine groups took 1,286.35 → 15,009.97 ms. Both cases checked hashes of group counts and totals.

### Subqueries and code lookups

- J20 kept 12,597,786 rows with two SEMI joins and nested IN. J21 kept 14,116,875 with a preaggregated join and correlated average. J22 used the same view with GROUP BY and HAVING.
- J23 used the same scalar lookup and found 4,586,755 rows without code names. J24 compared two LEFT JOINs with two scalar subqueries at 211.77 → 239.83 ms. Defaults agreed for NULL and missing codes. The comparison relies on unique lookup keys because duplicate keys change scalar query behavior.

### Large WITH clauses and membership tests

References use explicit SEMI and ANTI joins. Targets use EXISTS, NOT EXISTS or IN. Counts below describe logical conditions. Decorrelation can introduce extra joins or grouping.

| ID | Tables | Conditions | Rows retained | AS-IS → TO-BE | Change |
|---|---:|---|---:|---:|---:|
| J25 | 5 | SEMI 2 + ANTI 2 | 11,903,711 | 389.94 → 751.41ms | +92.7% |
| J26 | 7 | Two stages, SEMI 3 + ANTI 3 | 8,385,476 | 463.81 → 823.13ms | +77.5% |
| J27 | 5 | Duplicate and NULL codes, SEMI 2 + ANTI 2 | 12,069,266 | 595.13 → 610.93ms | +2.7% |

J25 and J26 references had zero HASH_GROUP_BY operators. The correlated versions had two and one respectively. J27 had two SEMI and two RIGHT_ANTI joins on both sides. The J25 and J26 differences need separate analysis before generalizing to other WITH clauses or membership tests.

J27 preserved 841,311 NULL secondary codes. NOT IN on a set containing NULL can change results. Replacing EXISTS with an inner join can multiply rows for duplicate codes.

### J19 latency and preaggregation

TO-BE medians were 16,122.22 ms with AS-IS first and 14,724.40 ms with TO-BE first. Profiled temporary storage peaked at 0.0 and 386.1 MiB respectively for AS-IS and TO-BE. TO-BE spent 13,700.9 ms in ORDER_BY summed across threads.

The [hierarchy translation](../../../src/parser/oracle_hierarchy.cpp#L357) at measurement time built row numbers, carried paths for cycle detection and rejoined the source for ordinary projections. J19 also sorted by path. Its outer aggregate ignores order. Computing counts and sums by depth inside the hierarchy removes that sort here and shrinks one cross join input from 30M rows to three.

**Additional diagnostic on TO-BE.** After one warm-up on the same data, the query below took 2,686.18, 2,583.46 and 2,667.44 ms. The median of 2,667.44 ms was 82.2% lower than J19 on TO-BE. All nine groups, 90M total rows and group hash sums agreed. This separate run combines two changes, so their individual contributions remain unknown.

```sql
SELECT count(*),sum(n),sum(hash(grp,lvl,n,amt))
FROM (
    SELECT c.k grp,t.lvl,t.n,t.amt
    FROM (
        SELECT level lvl,count(*) n,sum(id) amt
        FROM (SELECT id,mgr FROM j1) s
        START WITH mgr IS NULL CONNECT BY PRIOR id=mgr
        GROUP BY level
    ) t CROSS JOIN (SELECT k FROM codes WHERE k<3) c
) q;
```

Moving aggregation can change results if codes filter different rows or depend on the hierarchy. The test kept the default engine ordering behavior.

### BETWEEN range joins and merge joins

AS-IS used inclusive `>=` and `<=` and TO-BE used `BETWEEN x.a AND x.b`. J29 marked both bounds with `(+)`. Defaults were `nested_loop_join_threshold=5`, `merge_join_threshold=1000` and `prefer_range_joins=false`. Ten small ranges encouraged a merge join with these settings. EXPLAIN and profiles confirmed the operators on both builds.

| ID | Inputs and conditions | Operator on both sides | AS-IS → TO-BE | Change | Output rows |
|---|---|---|---:|---:|---:|
| J28 | 30M rows × 10 contiguous ranges | `PIECEWISE_MERGE_JOIN` | 763.05 → 800.27ms | +4.9% | 28,235,295 |
| J29 | 30M rows × 10 ranges, outer join | `PIECEWISE_MERGE_JOIN` | 862.47 → 813.73ms | -5.7% | 32,825,427 |
| J30 | 30M rows × 30M ranges | `IE_JOIN` | 4,903.17 → 4,887.31ms | -0.3% | 59,999,999 |

- J28 divided 0–999 into ranges of 100. It included 283,465 lower-bound and 282,769 upper-bound matches. The 1,764,705 NULL codes were excluded.
- J29 alternated widths of 120 and 80. Overlaps added 2,825,427 rows. The 4,586,737 unmatched rows included 1,764,705 NULLs and 2,822,032 gaps.
- J30 used `[id, id+1]` with 30,000,000 lower-bound and 29,999,999 upper-bound matches. IE_JOIN used both inequalities. Different input and match counts complicate throughput comparisons against small range tables.

J29 used the SQL below on TO-BE. The [combined CSV](scale30m_rerun.csv) includes both statements for each range test.

```sql
SELECT count(*),count(t.code),count(x.k),sum(hash(t.id,x.k))
FROM j1 t, (SELECT k,k*100 a,k*100+CASE WHEN k%2=0 THEN 119 ELSE 79 END b FROM codes WHERE k<10) x
WHERE t.code BETWEEN x.a(+) AND x.b(+);
```

## Five candidates for optimization

We repeated the original five comparisons. Proposals refer to the measured executable. Changes 1, 2, 4 and 5 were subsequently implemented in source. Number 3 was deferred due to limited usage.

| No. | Feature | ID | AS-IS → TO-BE | Change | Risk | Check |
|---:|---|---|---:|---:|---|---|
| 1 | Standalone weekday TO_CHAR | M11·M18 | 123.24 → 232.38ms / 103.18 → 243.11ms | +88.6% / +135.6% | Low | Avoid full calendar decomposition. |
| 2 | YEAR TO MONTH between dates | I11·I15 | 82.46 → 207.51ms / 134.10 → 200.03ms | +151.6% / +49.2% | Medium | Extract year and month from DATE and reuse constants. |
| 3 | Date WIDTH_BUCKET | R09 | 29.43 → 68.96ms | +134.3% | Low to medium | Use days when all three inputs store dates alone. |
| 4 | Integer NUMTOYMINTERVAL | I07·I16 | 56.41 → 89.44ms / 118.91 → 153.89ms | +58.6% / +29.4% | Low | Avoid DOUBLE for integers and fixed units. |
| 5 | Hypothetical CUME_DIST | R04 | 9.23 → 25.48ms | +176.1% | Low | One comparison for one integer key, constant and NULLS LAST. |

### 1. Standalone weekdays in TO_CHAR

Against seven fixed weekday names M11 rose 88.6% in Korean and M18 rose 135.6% in English. M10 against English strftime fell 24.7%. Standalone DAY and DY can use prepared names. Check mixed masks, case, padding, FM, Korean selection and date changes across time zones.

### 2. (a − b) YEAR TO MONTH

I11 counts integer months in the reference. I15 builds INTERVAL on both sides before extracting years and months, retaining a 65.92 ms gap. Both expressions on the compatibility binary differed by +48.4%. Restrict conversion changes to DATE pairs and preserve signs, year bounds, precision errors and NULL evaluation timing.

### 3. WIDTH_BUCKET with dates

R09 converted dates to TIMESTAMP. R13 used integer day offsets and took 29.86 ms on TO-BE. The R09 reference can benefit from fixed bounds and the data distribution. R13 cannot predict optimized timing. Preserve any time-of-day component.

### 4. NUMTOYMINTERVAL with integers

I16 hashes INTERVAL directly while I07 extracts months. I16 showed +34.98 ms across builds and +28.6% on one executable. Check bounds before converting years. Preserve fractional rounding, dynamic units, invalid units and NULL behavior.

### 5. Hypothetical CUME_DIST

R04 used `x <= 42` in AS-IS and an OR for preceding rows and ties in TO-BE. With OR on both sides R12 took 25.63 → 24.55 ms. Exclude NULLS FIRST, NULL targets, multiple keys and volatile expressions from a general rewrite. Include the hypothetical row even on empty input.

## Reference expressions and storage

| ID | Observation | Check |
|---|---|---|
| D11·D18 | MONTHS_BETWEEN against simplified D11 rose 122.5%. D18 including month ends fell 16.8%. | Reference dates also differ. Preserve two month ends, equal days, time differences and 31-day fractional months. |
| D17·D19 | D17 with different storage types took 9.55 → 18.37 ms. D19 reading seconds on both sides took 53.16 → 19.71 ms. | ORACLE_DATE preserves time that DATE would discard. |
| C10 | Deleting x and mapping empty output to NULL gave −61.4% across builds and +5.6% on one binary. | The reference includes NULLIF, so the timing cannot isolate REPLACE. |
| A04 | SUM KEEP showed −94.8% across builds and −95.2% on one executable. | The reference ranks before aggregating ties. Preserve ties and NULLs for both ranking and aggregation columns. |

## Expensive work on both sides

These medians include each entire statement. Expensive operations warrant investigation even when relative changes are small.

| Task | Measurements | Options and safeguards |
|---|---|---|
| H01·H02 hierarchies | H01 took 1,036.59 → 1,057.20 ms and H02 took 8,980.84 → 9,986.95 ms with paths, sibling order, cycle and leaf checks. | **High risk.** Check for unused recursive columns. Global visited sets or removing sibling order change results. |
| J13·J15 joins | +18.4% and −9.7%. Both use seven tables. | **Medium risk.** Inspect hash table projections and memory. Moving outer join filters into WHERE can lose unmatched rows. |
| J18·J19 hierarchies and cross joins | 753.78 ms and 15,009.97 ms. Input expands 12× and 3× before aggregation. | **Conditional.** For independent monthly weights and distributive aggregates, consider grouping first. Verify NULLs, duplicates, sum types and overflow. |
| J25–J27 SEMI and ANTI | 751.41 ms, 823.13 ms and 610.93 ms on TO-BE. | **Medium risk.** Compare deduplication cost with hash memory savings for repeated keys. Preserve correlation and NULL behavior. |
| W01–W08 windows | 1,105.12–1,198.17 ms on TO-BE. | **Conditional.** Check shared sorts across matching partitions, orders and frames. Reversing order can change cumulative frames and NULL handling. |
| A07·A09·A10 LISTAGG | 1,123.77 ms, 759.45 ms and 1,128.17 ms on TO-BE. | **Medium risk.** Reduce input columns while preserving order, duplicates, NULLs and cardinality. Switching between windows and grouped aggregates can change row counts. |
| F05·F06 loading | CSV took 490.56 → 517.10 ms and Parquet took 200.25 → 192.48 ms. | **Low risk.** Compare total cost of loading once for repeated scans. Align empty and NULL handling. |

### Profile evidence

Each of 40 cases had a separate warm-up and profile per build. Cumulative times sum operators by name and can exceed elapsed time due to parallelism. Peak buffers cover part of process memory. H02 profiles only the first million-row batch. The main table includes all 30 batches.

Four of 80 profiles used temporary storage. See [operator times, peak buffers and temporary storage](scale30m_rerun_profiles.csv).

| ID | Operator | Cumulative ms, AS-IS → TO-BE | Peak buffer MiB | Peak temporary space MiB |
|---|---|---:|---:|---:|
| I01 | PROJECTION | 1,137.9 → 611.5 | 62.4 → 62.6 | 0.0 → 0.0 |
| I08 | PROJECTION | 622.4 → 416.8 | 38.8 → 38.6 | 0.0 → 0.0 |
| I14 | PROJECTION | 6,663.3 → 3,225.7 | 184.8 → 184.8 | 0.0 → 0.0 |
| C10 | PROJECTION | 466.2 → 23.3 | 62.2 → 61.6 | 0.0 → 0.0 |
| M11 | PROJECTION | 689.9 → 1,646.3 | 62.6 → 62.8 | 0.0 → 0.0 |
| I11 | PROJECTION | 595.4 → 1,608.5 | 62.0 → 62.9 | 0.0 → 0.0 |
| I07 | PROJECTION | 383.6 → 653.0 | 38.8 → 38.9 | 0.0 → 0.0 |
| R04 | UNGROUPED_AGGREGATE | 49.6 → 173.7 | 99.6 → 99.6 | 0.0 → 0.0 |
| R09 | PROJECTION | 192.3 → 477.9 | 62.8 → 62.3 | 0.0 → 0.0 |
| A04 | WINDOW | 7,246.4 → 0.0 | 940.1 → 184.6 | 0.0 → 0.0 |
| W07 | WINDOW | 8,612.1 → 9,350.0 | 945.2 → 949.8 | 0.0 → 0.0 |
| H02 | HASH_JOIN | 316.2 → 350.4 | 655.1 → 739.6 | 0.0 → 0.0 |
| J13 | HASH_JOIN | 20,163.5 → 19,852.9 | 4,829.6 → 4,824.7 | 0.0 → 0.0 |
| J15 | HASH_JOIN | 32,253.3 → 32,720.0 | 5,722.3 → 5,722.7 | 0.0 → 42.7 |
| J18 | HASH_GROUP_BY | 4,863.0 → 6,238.2 | 134.8 → 134.8 | 0.0 → 0.0 |
| J19 | HASH_JOIN | 2,221.8 → 9,579.2 | 1,922.6 → 5,722.0 | 0.0 → 386.1 |
| J24 | HASH_JOIN | 601.4 → 626.7 | 144.8 → 144.8 | 0.0 → 0.0 |
| J25 | HASH_JOIN | 2,501.9 → 2,262.6 | 1,191.4 → 2,106.8 | 0.0 → 0.0 |
| J26 | HASH_JOIN | 2,504.6 → 3,851.2 | 1,457.3 → 2,452.1 | 0.0 → 0.0 |
| J27 | HASH_JOIN | 2,479.1 → 2,335.7 | 1,374.1 → 1,377.3 | 0.0 → 0.0 |
| J28 | PIECEWISE_MERGE_JOIN | 6,279.9 → 5,181.7 | 95.0 → 94.8 | 0.0 → 0.0 |
| J29 | PIECEWISE_MERGE_JOIN | 5,149.8 → 5,166.5 | 95.3 → 95.3 | 0.0 → 0.0 |
| J30 | IE_JOIN | 35,851.4 → 34,712.5 | 5,722.9 → 5,722.9 | 144.9 → 146.6 |

A missing operator contributes zero time. Another operator may perform the work. These separate profile runs cannot establish the full cause of timing differences from one peak measurement.

### Validation plan

1. Keep both binaries and alternate them on the same data with the same memory limits.
2. Supplement checksums with regression tests for NULL, return types, errors, duplicates, join predicate placement and time zone boundaries.
3. Discard both first runs and repeat with reversed order. Check for persistent differences, spill and memory growth.

## Full results

Times are medians per build in ms. 30M means 30 million rows and 30M×7 denotes seven such tables. J18 and J19 cross with 12 and three rows respectively. S01–S05 use 15M rows per side. Filters and LIMIT can reduce scans. Each H02 run sums 30 independent batches.

Relative means a slowdown of at least 20% and 10 ms. Long means TO-BE took at least 500 ms. Both flags can apply.

### B · Types and NULLs

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| B01 | Integer scan and aggregation | 30M | 6 | 8.04 | 8.07 | +0.02 | +0.3% | · |
| B02 | GROUP BY control | 30M | 6 | 22.07 | 22.52 | +0.45 | +2.0% | · |
| B03 | NUMBER(p), NUMBER(p,s) | 30M | 3 | 25.16 | 24.99 | -0.17 | -0.7% | · |
| B04 | VARCHAR2, NVARCHAR2 | 30M | 6 | 59.44 | 60.12 | +0.68 | +1.1% | · |
| B05 | BINARY_FLOAT, BINARY_DOUBLE | 30M | 6 | 30.58 | 25.01 | -5.57 | -18.2% | · |
| B06 | NVL with a numeric string | 30M | 3 | 16.38 | 20.15 | +3.77 | +23.0% | · |
| B07 | NVL2 NULL branch | 30M | 3 | 20.21 | 20.09 | -0.12 | -0.6% | · |
| B08 | DECODE with equal NULLs | 30M | 3 | 30.92 | 27.06 | -3.86 | -12.5% | · |
| B09 | NVL with character precedence | 30M | 3 | 87.49 | 90.28 | +2.79 | +3.2% | · |
| B10 | DUAL with a constant | 30M | 6 | 21.16 | 23.50 | +2.34 | +11.0% | · |
| B11 | SYSDATE, CURRENT_DATE, SYSTIMESTAMP | 30M | 6 | 6.37 | 7.14 | +0.76 | +11.9% | · |

### C · Strings and implicit conversions

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| C01 | Arithmetic with numeric strings | 30M | 3 | 22.42 | 24.22 | +1.80 | +8.0% | · |
| C02 | Comparisons, IN and BETWEEN | 30M | 3 | 43.30 | 49.94 | +6.64 | +15.3% | · |
| C03 | Concatenation with one NULL | 30M | 3 | 175.40 | 126.07 | -49.32 | -28.1% | · |
| C04 | Concatenation with a number | 30M | 6 | 181.81 | 160.81 | -21.00 | -11.6% | · |
| C05 | CONCAT with two nullable operands | 30M | 3 | 216.55 | 169.90 | -46.65 | -21.5% | · |
| C06 | TRIM with empty results mapped to NULL | 30M | 3 | 89.52 | 35.78 | -53.74 | -60.0% | · |
| C07 | LTRIM, RTRIM | 30M | 3 | 123.04 | 67.12 | -55.92 | -45.5% | · |
| C08 | SUBSTR with zero length | 30M | 3 | 102.82 | 35.03 | -67.79 | -65.9% | · |
| C09 | REPLACE substitution | 30M | 6 | 36.61 | 37.44 | +0.83 | +2.3% | · |
| C10 | REPLACE deletion | 30M | 6 | 94.29 | 36.41 | -57.89 | -61.4% | · |
| C11 | Empty literals, spaces and NULLs | 30M | 3 | 44.59 | 49.31 | +4.72 | +10.6% | · |
| C12 | Implicit numeric conversion in NVL2 | 30M | 3 | 30.52 | 30.39 | -0.13 | -0.4% | · |

### S · Set operations

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| S01 | UNION ALL | 30M | 3 | 30.02 | 26.84 | -3.18 | -10.6% | · |
| S02 | UNION | 30M | 3 | 32.63 | 33.82 | +1.19 | +3.7% | · |
| S03 | INTERSECT | 30M | 3 | 69.70 | 68.76 | -0.94 | -1.4% | · |
| S04 | MINUS | 30M | 3 | 66.26 | 73.62 | +7.36 | +11.1% | · |
| S05 | MINUS ALL | 30M | 3 | 509.74 | 541.64 | +31.90 | +6.3% | Long |
| S06 | UNION ALL with empty text | 30M+1 | 6 | 7.51 | 7.21 | -0.29 | -3.9% | · |
| S07 | EXCEPT with matching types | 30M | 6 | 31.53 | 31.53 | -0.01 | -0.0% | · |

### J · Joins and row numbers

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| J01 | (+) outer join with a predicate | 30M | 3 | 32.23 | 28.12 | -4.11 | -12.8% | · |
| J02 | Reversed and chained (+) outer joins | 30M | 3 | 70.67 | 72.44 | +1.77 | +2.5% | · |
| J03 | ROWNUM projection | 30M | 3 | 11.62 | 14.35 | +2.73 | +23.5% | · |
| J04 | ROWNUM limit | 30M→3M | 3 | 2.80 | 2.77 | -0.03 | -1.0% | · |
| J05 | ROWNUM top 100 after sorting | 30M→100 | 6 | 32.80 | 35.86 | +3.05 | +9.3% | · |
| J06 | DUAL CONNECT BY LEVEL | 30M | 3 | 132.48 | 131.36 | -1.12 | -0.8% | · |
| J07 | (+) with an inline view | 30M | 3 | 30.65 | 28.24 | -2.41 | -7.9% | · |
| J08 | Inner join of 2 tables | 30M×2 | 6 | 413.13 | 445.83 | +32.71 | +7.9% | · |
| J09 | Inner join of 3 tables | 30M×3 | 3 | 808.50 | 798.91 | -9.59 | -1.2% | Long |
| J10 | Inner join of 4 tables | 30M×4 | 3 | 1,186.59 | 1,188.96 | +2.37 | +0.2% | Long |
| J11 | Inner join of 5 tables | 30M×5 | 3 | 1,541.46 | 1,522.45 | -19.01 | -1.2% | Long |
| J12 | Inner join of 6 tables | 30M×6 | 3 | 2,105.47 | 2,138.89 | +33.42 | +1.6% | Long |
| J13 | Inner join of 7 tables | 30M×7 | 6 | 2,365.44 | 2,799.73 | +434.29 | +18.4% | Long |
| J14 | Three independent (+) outer joins | 30M×4 | 3 | 903.33 | 1,012.49 | +109.17 | +12.1% | Long |
| J15 | Seven tables with chained (+) outer joins | 30M×7 | 6 | 4,565.19 | 4,121.08 | -444.10 | -9.7% | Long |
| J16 | (+) predicate referencing two preceding tables | 30M×3 | 3 | 947.34 | 1,013.32 | +65.98 | +7.0% | Long |
| J17 | FULL OUTER JOIN with unmatched rows on both sides | 30M×3 | 6 | 665.89 | 630.28 | -35.61 | -5.3% | Long |
| J18 | CONNECT BY LEVEL with a 12-month cross join and grouping | 30M×12 rows | 3 | 780.36 | 753.78 | -26.59 | -3.4% | Long |
| J19 | CONNECT BY PRIOR with a code cross join and grouping | 30M×3 rows | 6 | 1,286.35 | 15,009.97 | +13,723.62 | +1066.9% | Relative and Long |
| J20 | Nested IN subqueries | 30M×3 | 3 | 204.98 | 195.81 | -9.17 | -4.5% | · |
| J21 | Correlated subquery above the per-code average | 30M×2 | 3 | 138.21 | 142.34 | +4.13 | +3.0% | · |
| J22 | Inline view with GROUP BY and HAVING | 30M×2 | 6 | 137.08 | 136.07 | -1.01 | -0.7% | · |
| J23 | Single scalar code lookup | 30M+900 | 6 | 118.93 | 112.93 | -6.00 | -5.0% | · |
| J24 | Two scalar code lookups with fallback values | 30M+900×2 | 6 | 211.77 | 239.83 | +28.06 | +13.2% | · |
| J25 | WITH, two semi joins and two anti joins | 30M×5 | 6 | 389.94 | 751.41 | +361.47 | +92.7% | Relative and Long |
| J26 | Two-stage WITH, three semi joins and three anti joins | 30M×7 | 6 | 463.81 | 823.13 | +359.32 | +77.5% | Relative and Long |
| J27 | Two semi and two anti joins with duplicates and NULL codes | 30M×5 | 6 | 595.13 | 610.93 | +15.80 | +2.7% | Long |
| J28 | Inner range join with ten adjacent bands and inclusive endpoints | 30M×10 rows | 6 | 763.05 | 800.27 | +37.22 | +4.9% | Long |
| J29 | (+) range join with overlaps, gaps and NULLs | 30M×10 rows | 6 | 862.47 | 813.73 | -48.74 | -5.7% | Long |
| J30 | Range join with overlapping intervals | 30M×2 | 3 | 4,903.17 | 4,887.31 | -15.86 | -0.3% | Long |

### P · Prepared statements, recursive CTEs and short-circuit evaluation

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| P01 | NVL with a bound empty string | 30M | 3 | 34.19 | 35.01 | +0.82 | +2.4% | · |
| P02 | ROWNUM with a bound limit | 30M→3M | 3 | 2.90 | 3.23 | +0.33 | +11.5% | · |
| P03 | CONNECT BY LEVEL with a bound limit | 30M | 3 | 64.11 | 65.96 | +1.84 | +2.9% | · |
| P04 | Recursive CTE with an empty string anchor | 10M→30M | 3 | 20.63 | 19.92 | -0.71 | -3.5% | · |
| P05 | NVL2 short-circuit evaluation | 30M | 3 | 12.29 | 12.11 | -0.18 | -1.5% | · |

### H · Hierarchies

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| H01 | CONNECT BY PRIOR with cycle detection | 30M | 3 | 1,036.59 | 1,057.20 | +20.61 | +2.0% | Long |
| H02 | NOCYCLE with root, parent, path, leaf and cycle flags and sibling order | 1M×30 | 3 | 8,980.84 | 9,986.95 | +1,006.10 | +11.2% | Long |

### F · CSV and Parquet

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| F01 | Empty strings in Parquet | 30M | 6 | 40.20 | 40.22 | +0.03 | +0.1% | · |
| F02 | CSV default NULL handling | 30M | 6 | 360.33 | 371.21 | +10.88 | +3.0% | · |
| F03 | CSV preserving quoted empty fields | 30M | 6 | 356.07 | 382.69 | +26.62 | +7.5% | · |
| F04 | Explicit NULL normalization in Parquet | 30M | 6 | 51.42 | 51.46 | +0.04 | +0.1% | · |
| F05 | COPY FROM CSV | 30M | 3 | 490.56 | 517.10 | +26.54 | +5.4% | Long |
| F06 | COPY FROM PARQUET | 30M | 3 | 200.25 | 192.48 | -7.76 | -3.9% | · |
| F07 | INSERT with file input normalization | 30M | 6 | 200.76 | 203.84 | +3.08 | +1.5% | · |

### D · Dates and calendars

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| D01 | DATE plus an integer | 30M | 6 | 37.07 | 40.29 | +3.21 | +8.7% | · |
| D02 | DATE − DATE | 30M | 6 | 9.25 | 8.52 | -0.73 | -7.8% | · |
| D03 | Adding fractional days from text | 30M | 3 | 135.22 | 77.01 | -58.21 | -43.0% | · |
| D04 | TIMESTAMP minus fractional days | 30M | 3 | 119.42 | 75.86 | -43.56 | -36.5% | · |
| D05 | DATE difference including time of day | 30M | 3 | 97.92 | 74.88 | -23.05 | -23.5% | · |
| D06 | CAST AS DATE with second precision | 30M | 3 | 94.56 | 86.58 | -7.98 | -8.4% | · |
| D07 | ADD_MONTHS | 30M | 3 | 201.78 | 157.84 | -43.95 | -21.8% | · |
| D08 | ADD_MONTHS at month end | 30M | 3 | 258.42 | 232.32 | -26.10 | -10.1% | · |
| D09 | LAST_DAY preserving time of day | 30M | 3 | 282.18 | 148.39 | -133.79 | -47.4% | · |
| D10 | NEXT_DAY | 30M | 3 | 167.71 | 138.02 | -29.69 | -17.7% | · |
| D11 | Fractional MONTHS_BETWEEN | 30M | 6 | 89.93 | 200.12 | +110.19 | +122.5% | Relative |
| D12 | TRUNC to month | 30M | 3 | 173.01 | 195.45 | +22.45 | +13.0% | · |
| D13 | TRUNC to ISO week | 30M | 6 | 103.36 | 116.92 | +13.56 | +13.1% | · |
| D14 | ROUND to day | 30M | 3 | 124.80 | 93.29 | -31.51 | -25.2% | · |
| D15 | ROUND to month | 30M | 3 | 259.93 | 205.83 | -54.10 | -20.8% | · |
| D16 | Numeric TRUNC | 30M | 6 | 13.43 | 13.16 | -0.27 | -2.0% | · |
| D17 | ORACLE_DATE against date-only storage | 30M | 6 | 9.55 | 18.37 | +8.82 | +92.4% | · |
| D18 | MONTHS_BETWEEN with month-end rules | 30M | 6 | 240.55 | 200.21 | -40.34 | -16.8% | · |
| D19 | ORACLE_DATE with matching second precision | 30M | 6 | 53.16 | 19.71 | -33.45 | -62.9% | · |
| D20 | ORACLE_DATE filter at second precision | 30M | 3 | 13.88 | 13.25 | -0.62 | -4.5% | · |
| D21 | Days plus DATE | 30M | 3 | 130.96 | 79.74 | -51.22 | -39.1% | · |

### I · INTERVAL

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| I01 | DATE + HOUR | 30M | 6 | 132.77 | 91.13 | -41.64 | -31.4% | · |
| I02 | TIMESTAMP + DAY | 30M | 6 | 97.88 | 103.57 | +5.68 | +5.8% | · |
| I03 | TIMESTAMP + MONTH | 30M | 6 | 166.02 | 152.72 | -13.30 | -8.0% | · |
| I04 | YEAR TO MONTH literal | 30M | 3 | 186.60 | 166.15 | -20.45 | -11.0% | · |
| I05 | DAY TO SECOND literal | 30M | 3 | 100.52 | 101.14 | +0.62 | +0.6% | · |
| I06 | NUMTODSINTERVAL | 30M | 3 | 62.82 | 61.91 | -0.91 | -1.5% | · |
| I07 | NUMTOYMINTERVAL | 30M | 6 | 56.41 | 89.44 | +33.03 | +58.6% | Relative |
| I08 | INTERVAL multiplication | 30M | 6 | 81.93 | 62.85 | -19.07 | -23.3% | · |
| I09 | INTERVAL addition and division | 30M | 6 | 208.79 | 195.17 | -13.63 | -6.5% | · |
| I10 | DAY TO SECOND difference | 30M | 6 | 108.41 | 111.20 | +2.79 | +2.6% | · |
| I11 | YEAR TO MONTH difference | 30M | 6 | 82.46 | 207.51 | +125.05 | +151.6% | Relative |
| I12 | TO_DSINTERVAL with variable text | 30M | 3 | 652.90 | 402.59 | -250.31 | -38.3% | · |
| I13 | TO_YMINTERVAL · ISO | 30M | 3 | 610.46 | 408.68 | -201.78 | -33.1% | · |
| I14 | TIMESTAMP WITH TIME ZONE plus INTERVAL | 30M | 6 | 901.55 | 430.89 | -470.66 | -52.2% | · |
| I15 | YEAR TO MONTH with INTERVAL construction on both sides | 30M | 6 | 134.10 | 200.03 | +65.92 | +49.2% | Relative |
| I16 | NUMTOYMINTERVAL construction only | 30M | 6 | 118.91 | 153.89 | +34.98 | +29.4% | Relative |
| I17 | INTERVAL − INTERVAL | 30M | 6 | 106.97 | 105.09 | -1.88 | -1.8% | · |
| I18 | Year-month and day-time intervals from text | 30M | 3 | 222.46 | 210.63 | -11.84 | -5.3% | · |

### M · Date and numeric formatting

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| M01 | TO_DATE · YYYYMMDD | 30M | 3 | 199.63 | 126.25 | -73.37 | -36.8% | · |
| M02 | TO_DATE · YYYY-MM-DD | 30M | 3 | 215.27 | 131.50 | -83.77 | -38.9% | · |
| M03 | TO_DATE · YYYY-MM-DD HH24:MI:SS | 30M | 3 | 375.90 | 218.88 | -157.02 | -41.8% | · |
| M04 | TO_DATE · RRMMDD | 30M | 6 | 190.65 | 214.32 | +23.68 | +12.4% | · |
| M05 | TO_DATE · FXYYYY-MM-DD | 30M | 6 | 212.57 | 221.48 | +8.91 | +4.2% | · |
| M06 | TO_TIMESTAMP | 30M | 3 | 378.86 | 368.73 | -10.13 | -2.7% | · |
| M07 | TO_CHAR · YYYYMMDD | 30M | 3 | 299.52 | 215.11 | -84.41 | -28.2% | · |
| M08 | TO_CHAR date and time | 30M | 3 | 392.21 | 212.28 | -179.93 | -45.9% | · |
| M09 | TO_CHAR ISO week | 30M | 3 | 558.60 | 561.65 | +3.05 | +0.5% | Long |
| M10 | TO_CHAR · FMDay | 30M | 6 | 328.25 | 247.28 | -80.97 | -24.7% | · |
| M11 | TO_CHAR Korean weekday | 30M | 6 | 123.24 | 232.38 | +109.15 | +88.6% | Relative |
| M12 | TO_CHAR thousands separators | 30M | 3 | 823.07 | 316.61 | -506.46 | -61.5% | · |
| M13 | TO_CHAR with NLS numeric characters | 30M | 3 | 879.80 | 173.64 | -706.16 | -80.3% | · |
| M14 | TO_CHAR FF3 and fixed text | 30M | 3 | 419.33 | 423.88 | +4.55 | +1.1% | · |
| M15 | TO_DATE default conversion | 30M | 3 | 245.11 | 246.57 | +1.45 | +0.6% | · |
| M16 | TO_CHAR default conversion | 30M | 3 | 110.39 | 112.06 | +1.67 | +1.5% | · |
| M17 | TRUNC with precision supplied as text | 30M | 3 | 15.61 | 12.80 | -2.81 | -18.0% | · |
| M18 | TO_CHAR against an English weekday lookup | 30M | 6 | 103.18 | 243.11 | +139.93 | +135.6% | Relative |

### A · Analytic aggregates and percentiles

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| A01 | RATIO_TO_REPORT | 30M | 3 | 86.34 | 80.34 | -6.00 | -6.9% | · |
| A02 | MAX KEEP with ties | 30M | 3 | 129.37 | 125.86 | -3.52 | -2.7% | · |
| A03 | MIN KEEP with ties | 30M | 3 | 129.34 | 129.01 | -0.33 | -0.3% | · |
| A04 | SUM KEEP with ties | 30M | 3 | 887.36 | 45.74 | -841.62 | -94.8% | · |
| A05 | COUNT, AVG, STDDEV, VARIANCE KEEP | 30M | 3 | 871.65 | 93.41 | -778.24 | -89.3% | · |
| A06 | KEEP OVER partition total | 30M | 3 | 638.25 | 94.13 | -544.12 | -85.3% | · |
| A07 | Ordered LISTAGG | 30M | 3 | 1,116.77 | 1,123.77 | +7.00 | +0.6% | Long |
| A08 | LISTAGG DISTINCT | 30M | 3 | 87.75 | 82.60 | -5.15 | -5.9% | · |
| A09 | LISTAGG OVER without a delimiter | 30M | 3 | 1,198.42 | 759.45 | -438.97 | -36.6% | Long |
| A10 | LISTAGG with an empty delimiter | 30M | 6 | 1,131.19 | 1,128.17 | -3.01 | -0.3% | Long |
| A11 | PERCENTILE_CONT OVER | 30M | 3 | 224.90 | 223.58 | -1.31 | -0.6% | · |
| A12 | PERCENTILE_DISC OVER · DESC | 30M | 3 | 200.65 | 205.61 | +4.96 | +2.5% | · |

### W · Window functions

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| W01 | LAG IGNORE NULLS | 30M | 3 | 1,199.43 | 1,164.97 | -34.46 | -2.9% | Long |
| W02 | LEAD IGNORE NULLS | 30M | 3 | 1,170.11 | 1,144.06 | -26.05 | -2.2% | Long |
| W03 | FIRST_VALUE IGNORE NULLS | 30M | 3 | 1,126.00 | 1,105.12 | -20.88 | -1.9% | Long |
| W04 | LAST_VALUE IGNORE NULLS | 30M | 3 | 1,132.31 | 1,115.73 | -16.57 | -1.5% | Long |
| W05 | NTH_VALUE IGNORE NULLS | 30M | 3 | 1,183.91 | 1,146.71 | -37.20 | -3.1% | Long |
| W06 | NTH_VALUE FROM FIRST · RESPECT NULLS | 30M | 3 | 1,173.28 | 1,149.13 | -24.15 | -2.1% | Long |
| W07 | NTH_VALUE FROM LAST · 1 | 30M | 3 | 1,149.61 | 1,198.17 | +48.56 | +4.2% | Long |
| W08 | NTH_VALUE FROM LAST · 2 | 30M | 3 | 1,194.03 | 1,173.09 | -20.94 | -1.8% | Long |

### R · Hypothetical ranks, variance and buckets

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| R01 | Hypothetical RANK | 30M | 3 | 9.15 | 9.89 | +0.75 | +8.2% | · |
| R02 | Hypothetical DENSE_RANK | 30M | 3 | 16.14 | 16.09 | -0.05 | -0.3% | · |
| R03 | Hypothetical PERCENT_RANK | 30M | 3 | 8.61 | 8.94 | +0.33 | +3.9% | · |
| R04 | Hypothetical CUME_DIST | 30M | 6 | 9.23 | 25.48 | +16.25 | +176.1% | Relative |
| R05 | Hypothetical DENSE_RANK with multiple keys | 30M | 3 | 81.83 | 64.54 | -17.29 | -21.1% | · |
| R06 | STDDEV, VARIANCE | 30M | 6 | 54.44 | 55.42 | +0.98 | +1.8% | · |
| R07 | WIDTH_BUCKET with integers | 30M | 3 | 41.24 | 27.88 | -13.36 | -32.4% | · |
| R08 | WIDTH_BUCKET with descending decimals | 30M | 3 | 41.34 | 30.17 | -11.17 | -27.0% | · |
| R09 | WIDTH_BUCKET with dates | 30M | 6 | 29.43 | 68.96 | +39.53 | +134.3% | Relative |
| R10 | WIDTH_BUCKET with numeric strings | 30M | 3 | 37.21 | 25.62 | -11.59 | -31.2% | · |
| R11 | STDDEV and VARIANCE for small groups including singletons | 30M | 6 | 164.77 | 158.21 | -6.56 | -4.0% | · |
| R12 | CUME_DIST with an expanded control expression | 30M | 6 | 25.63 | 24.55 | -1.09 | -4.2% | · |
| R13 | WIDTH_BUCKET with dates expressed as day offsets | 30M | 6 | 31.96 | 29.86 | -2.10 | -6.6% | · |

### N · Native DuckDB controls

| ID | Case | Scope | Runs per side | AS-IS ms | TO-BE ms | Delta ms | Change | Flag |
|---|---|---|---:|---:|---:|---:|---:|---|
| N01 | ROLLUP, GROUPING_ID | 30M | 6 | 151.91 | 148.17 | -3.74 | -2.5% | · |
| N02 | CUBE subtotals across dimensions | 30M | 6 | 153.03 | 144.51 | -8.51 | -5.6% | · |
| N03 | PIVOT | 30M | 6 | 43.35 | 42.48 | -0.87 | -2.0% | · |
| N04 | MEDIAN | 30M | 6 | 124.29 | 133.59 | +9.30 | +7.5% | · |
| N05 | NTILE, ROW_NUMBER, RANK, DENSE_RANK | 30M | 6 | 1,215.86 | 1,202.62 | -13.24 | -1.1% | Long |
| N06 | REGEXP_MATCHES, REGEXP_REPLACE, REGEXP_EXTRACT | 30M | 6 | 76.40 | 76.86 | +0.46 | +0.6% | · |
| N07 | GROUPING SETS | 30M | 6 | 41.56 | 40.93 | -0.64 | -1.5% | · |

## Reproduction

These Windows x64 executables were used for measurement. Build flags and metadata can affect their hashes.

| Path | Version | SHA-256 |
|---|---|---|
| `build/oracle/duckdb-baseline.exe` | `v2.1.0-dev98435 (Development Version) bdceff3c1f` | `B3942C3A2DE0ADC65891E9E5B54B583C9EABB0AEAA2C84BA9FE340F256873047` |
| `build/oracle/duckdb.exe` | `v2.1.0-dev98442 (Development Version) 02e70a5a20` | `F41F0BBBFCCD2314C53984BA6041A57A7E58495E1360CA18484F53C0DE281F4A` |

We reused existing data. On a fresh installation run the following two creation commands once. Creation stops if the database exists.

```powershell
$bench = 'extension/oracle_compat/benchmark/scale30m.py'
python -X utf8 $bench --create
python -X utf8 $bench --joins --create
```

Run the commands sequentially from the repository root. `--joins --check` uses temporary tables with 30,000 rows each and saves no timings.

```powershell
$bench = 'extension/oracle_compat/benchmark/scale30m.py'
python -X utf8 $bench --joins --check
python -X utf8 $bench
python -X utf8 $bench --joins
python -X utf8 $bench --trial 2 --cases 'A10|B01|B02|B04|B05|B10|B11|C04|C09|C10|D01|D02|D11|D13|D16|D17|D18|D19|F01|F02|F03|F04|F07|I01|I02|I03|I07|I08|I09|I10|I11|I14|I15|I16|I17|J05|M04|M05|M10|M11|M18|N01|N02|N03|N04|N05|N06|N07|R04|R06|R09|R11|R12|R13|S06|S07'
python -X utf8 $bench --joins --trial 2 --cases 'J08|J13|J15|J17|J19|J22|J23|J24|J25|J26|J27|J28|J29'
python -X utf8 $bench --same --cases 'A04|B01|B04|C10|D01|D11|D17|D18|I01|I07|I08|I11|I14|I15|I16|J05|M04|M11|M18|R04|R09|R11|R12|R13'
python -X utf8 $bench --joins --same --cases 'J13|J24|J25|J26'
python -X utf8 $bench --profile --cases 'A04|A07|B04|C10|D01|D11|D17|D18|H02|I01|I07|I08|I11|I14|I15|I16|J05|M04|M09|M11|M18|R04|R09|R11|R12|R13|W07'
python -X utf8 $bench --joins --profile --cases 'J13|J15|J18|J19|J21|J23|J24|J25|J26|J27|J28|J29|J30'
python -X utf8 $bench --export
python -X utf8 $bench --joins --export
```

- Results go to `build/oracle/scale30m/warm1/` and `build/oracle/scale30m/joins/warm1/`. The runner ignores older JSON and resumes only when SQL, versions, trial, repetitions and warm-up settings agree. Use a new trial ID for fresh measurements.
- The [combined CSV](scale30m_rerun.csv) has one header. `mode=run` compares builds and `mode=same` uses the compatibility executable twice. `warmup_runs_per_side` records discarded runs. `before_samples_ms` and `after_samples_ms` hold the three timed samples on each side.
- The separate J19 diagnostic used one warm-up and three measurements. It is excluded from the 171 pairs.
- The [profile CSV](scale30m_rerun_profiles.csv) sums times by operator name within each tree. Peak values apply to an entire run and cannot be added. H02 uses `@LO@` and `@HI@` as batch ID bounds.
