# Oracle SQL compatibility

This opt-in build lets the local DuckDB engine execute a subset of Oracle SQL. It requires no Oracle server or client. A normal DuckDB build does not register these names.

See the [v1.0.4 compatibility review](COMPATIBILITY-v1.0.4.md) for padding, significant decimal digits, numeric text arguments, trimming and performance-sensitive cases. The [v1.0.2 review](COMPATIBILITY-v1.0.2.md) covers earlier changes and other known limits.

## Windows x64 JDBC driver

Download [the v1.0.5 JAR](https://github.com/mjk0717/duckdb-oracle-compat/releases/download/v1.0.5/duckdb-oracle-compat-jdbc-v1.0.5-windows-x64.jar) and its [SHA-256 checksum](https://github.com/mjk0717/duckdb-oracle-compat/releases/download/v1.0.5/duckdb-oracle-compat-jdbc-v1.0.5-windows-x64.jar.sha256). The JAR includes the native Windows x64 engine.

In DBeaver, create a separate driver with this JAR as its only library. Set the driver class to `org.duckdb.DuckDBDriver`. Use `jdbc:duckdb:` for an in-memory database or `jdbc:duckdb:D:/data/example.duckdb` for a file. When upgrading, replace the previous JAR and restart DBeaver to reload the native library.

Starting with v1.0.5, unaliased Oracle conversions keep their SQL text as the result column name, including case
and spacing. For example, the first column below is named `TO_CHAR(TO_DATE('20240229', 'YYYYMMDD'), 'YYYY')`.
Use an explicit alias such as `year_text` for a stable name in an outer query or a view.

```sql
SELECT TO_CHAR(TO_DATE('20240229', 'YYYYMMDD'), 'YYYY'),
       TO_CHAR(DATE '2024-02-29', 'YYYY') AS year_text FROM dual;
```

The following query returns `007`, `700`, SQL NULL and `123.457`.

```sql
SELECT LPAD(7,3,'0'), RPAD(7,3,'0'), LPAD('7',0), '123.4567'::NUMBER FROM dual;
```

## Build and run

From the repository root, use a shell with CMake, Ninja, Python 3 and a C++ compiler on the path. On Windows, use a Visual Studio x64 developer shell.

```sh
cmake -S . -B build/oracle -G Ninja -DCMAKE_BUILD_TYPE=Release "-DDUCKDB_EXTENSION_CONFIGS=extension/oracle_compat/extension_config.cmake" -DBUILD_UNITTESTS=ON -DENABLE_UNITTEST_CPP_TESTS=OFF
cmake --build build/oracle --target shell test_loadable_extension --parallel 4
build/oracle/duckdb.exe
```

The configuration links the in-tree extension into the shell and enables the corresponding parser rules at compile time. No separate install is needed. On Linux and macOS, omit the `.exe` suffix.

```sql
SELECT NVL(NULL, 42), NVL2(NULL, 'present', 'missing'), dummy FROM dual;

CREATE TABLE emp (id NUMBER(9), name VARCHAR2(40), amount NUMBER(12,2));
INSERT INTO emp VALUES (1, 'Ada', 12.50), (2, 'Kim', NULL);
SELECT id, NVL(amount, 0) AS amount FROM emp ORDER BY id;
```

## Hierarchies and outer joins

```sql
CREATE TABLE org (id INTEGER, mgr INTEGER, nm VARCHAR2(40));
INSERT INTO org VALUES (1,NULL,'A'),(2,1,'D'),(3,1,'B'),(4,2,'F');

SELECT e.id, LEVEL, PRIOR e.nm AS parent, CONNECT_BY_ROOT e.nm AS root,
       SYS_CONNECT_BY_PATH(e.nm,'/') AS path, CONNECT_BY_ISLEAF AS leaf,
       CONNECT_BY_ISCYCLE AS cycle
FROM org e
START WITH e.mgr IS NULL
CONNECT BY NOCYCLE PRIOR e.id = e.mgr
ORDER SIBLINGS BY e.nm;

SELECT e.nm, m.nm AS manager
FROM org e, org m
WHERE e.mgr = m.id(+) AND m.nm(+) = 'A'
ORDER BY e.id;

SELECT e.id, m.nm AS manager, LEVEL
FROM org e, org m
WHERE e.mgr = m.id(+)
START WITH e.mgr IS NULL
CONNECT BY PRIOR e.id = e.mgr
ORDER SIBLINGS BY e.nm;

SELECT LEVEL FROM dual CONNECT BY LEVEL <= 10;
SELECT ROWNUM AS rn, nm FROM (SELECT nm FROM org ORDER BY nm) WHERE ROWNUM <= 3;
```

* Use `PRIOR` on either side of the relationship. Parenthesize compound operands. With no `START WITH`, every input row is a root. The join runs before traversal and residual `WHERE` filters run afterwards. A filtered parent can have visible descendants. A regular `ORDER BY` sorts the final rows. Use `ORDER SIBLINGS BY` for depth-first output with sorted children.
* A repeated input row on the current path raises an error. `NOCYCLE` drops that edge. `CONNECT_BY_ISCYCLE` requires `NOCYCLE` and flags the parent of a repeated child. Leaf checks ignore blocked edges. Path separators must be string literals. Separators in values are not escaped or rejected.
* For `(+)`, qualify both join keys and mark the optional side of each condition that belongs in the join. Conditions without markers stay in `WHERE`. The translator handles reversed directions, compound conditions, chained optional tables and inline views. Markers in `OR`, `IN` or subquery predicates, circular dependencies, and mixing markers with ANSI joins in one block are rejected. Use explicit columns if the input order must change.
* For a joined hierarchy, use distinct aliases and qualified columns, or put the join in an inline view. Use an inline view for complex inner joins, or for parent and path filters combined with `(+)`. Keep the `__ora_` prefix and hierarchy pseudocolumn names free in hierarchy inputs.
* A single bounded `LEVEL <= n` or `LEVEL < n` on `DUAL` uses `generate_series`. The root is present even for zero or NULL bounds unless excluded by `START WITH`. This path supports a numeric bound and integer levels, with no parent or path expressions. Leaf flags need a literal or parameter bound. Other traversals require `PRIOR`. General unbounded row generators are unsupported.

## Scope

| Input | DuckDB representation | Limits |
| --- | --- | --- |
| `NUMBER` | `DECIMAL(18,3)` | Since v1.0.1, casts and column declarations use DuckDB's default precision and scale. |
| `NUMBER(p)`, `NUMBER(p,s)` | `DECIMAL(p,s)` | `1 <= p <= 18`, `0 <= s <= p`. Omitted scale defaults to zero. |
| `VARCHAR2` as a cast target | `VARCHAR` | v1.0.1 accepts `'a'::VARCHAR2`, `CAST(42 AS VARCHAR2)` and `TRY_CAST(x AS VARCHAR2)`. Column declarations still require a length. |
| `VARCHAR2(n)`, `NVARCHAR2(n)` | `VARCHAR` | A supplied length must be positive. As with DuckDB `VARCHAR(n)`, the size is not enforced on writes. No BYTE/CHAR qualifiers or national character set conversion. |
| `BINARY_FLOAT`, `BINARY_DOUBLE` | `FLOAT`, `DOUBLE` | Native DuckDB floating-point behavior. |
| `NVL(x, y)` | `COALESCE(x, y)` | Character first operands select a character fallback. Numeric first operands accept numeric text literals. Evaluation short-circuits. |
| `NVL2(x, y, z)` | `CASE WHEN x IS NOT NULL THEN y ELSE z END` | Applies the same type rule to y and z. |
| `DECODE(x, search, result, ... [, default])` | Null-safe `CASE` | First match wins, NULL matches NULL, and omitted defaults yield NULL. DuckDB type resolution applies. One- and two-argument calls keep their existing behavior. |
| `MINUS`, `MINUS ALL` | `EXCEPT`, `EXCEPT ALL` | Query blocks, including nested queries. |
| `ROWNUM` | Input limit or `row_number() OVER ()` | One-based projection. Filters support a literal or parameter with `<`, `<=`, `=`, `>`, `>=` and top-level AND. The input limit precedes aggregation and final sorting. Sort in an inline view to get the top rows by a particular key. |
| `SYSDATE`, `CURRENT_DATE`, `SYSTIMESTAMP` | `TIMESTAMP_S`, `TIMESTAMP_S`, timestamp with time zone | DuckDB transaction time and session time zone. Local time uses ICU. Real columns take precedence. |
| `DUAL` | System view | One row with `DUMMY = 'X'`. A local table can shadow it. |

Unqualified `NVL`, `NVL2` and multi-argument `DECODE` calls become native expressions during parsing and binding. These names take precedence over user functions in the compatibility build. Use schema-qualified names for custom functions. Type constructors run at bind time. Tables store native DuckDB types. SQL referring to compatibility names needs this build when it is parsed and bound.

The query translator runs only after the native grammar fails. It uses tokens and query blocks, and binds anonymous parameters in their original order. A translated statement needs another parser pass. For repeated statements, use prepared queries. Error locations can refer to generated SQL. Use DuckDB parameter syntax. This subset does not implement PL/SQL or arbitrary Oracle statements.

Hierarchy execution materializes the input once and tracks a list of row identifiers per path. A recursive join runs for each depth. Deep chains can require quadratic path work, and branching graphs can have many paths to a single node. Use selective roots and a depth bound in `CONNECT BY` where appropriate. Sibling order, display paths, leaf and cycle flags add work. Simple depth aggregates without filters or trailing clauses skip the final join and sort.

A single-source walk projecting only `LEVEL` and direct `PRIOR` key columns can read these values from the recursive result. It still checks cycles by physical row identity. For a plain walk feeding an order-independent aggregate such as `COUNT(*)` and integer `SUM(id)`, the optimizer can discard the implicit traversal sort through simple column projections and cross products. A limit, a window, an order-sensitive aggregate or an explicit `ORDER SIBLINGS BY` prevents this optimization.

Bare `NUMBER` uses a fixed scale in this fork. [Oracle's unconstrained NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Data-Types.html) allows varying fractional precision. The fork stores up to 15 integer digits and rounds to three fractional digits. For example, `'123.4567'::NUMBER` yields `123.457`, and `'0.0001'::NUMBER` yields `0.000`. Use an explicit scale for finer amounts. Overflow raises an error in a regular cast and returns NULL in `TRY_CAST`. Explicit `NUMBER` precision above 18 remains unsupported. Calculations may widen under DuckDB's normal arithmetic rules.

## Regular expressions

Version 1.0.1 adds `REGEXP_LIKE`, `REGEXP_INSTR`, `REGEXP_SUBSTR` and Oracle-style `REGEXP_REPLACE` to the `REGEXP_COUNT` support shipped in v1.0.0. When upgrading, check any three-argument `REGEXP_REPLACE` calls that depend on replacing only the first match. Use `main.regexp_replace` to retain that behavior.

All five calls take `source_char, pattern` first. Optional arguments are positional and follow the order shown below.

| Function | Optional arguments | Result |
|---|---|---|
| [REGEXP_LIKE](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Pattern-matching-Conditions.html) | `match_param` | BOOLEAN indicating whether any substring matches |
| [REGEXP_COUNT](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/REGEXP_COUNT.html) | `position, match_param` | BIGINT count of non-overlapping matches, or 0 |
| [REGEXP_INSTR](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/REGEXP_INSTR.html) | `position, occurrence, return_option, match_param, subexpr` | BIGINT character position, or 0 for a missing match or group |
| [REGEXP_SUBSTR](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/REGEXP_SUBSTR.html) | `position, occurrence, match_param, subexpr` | Matched text, or NULL for a missing or empty match |
| [REGEXP_REPLACE](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/REGEXP_REPLACE.html) | `replace_string, position, occurrence, match_param` | Updated text, or the original input if no match was selected |

```sql
SELECT REGEXP_LIKE('Order 42', '^order', 'i') FROM dual;                  -- true
SELECT REGEXP_COUNT('a,b,,c', ',') FROM dual;                             -- 3
SELECT REGEXP_INSTR('é12x34', '[0-9]+', 1, 2, 1) FROM dual;              -- 7
SELECT REGEXP_SUBSTR('a12 b34', '([a-z])([0-9]+)', 1, 2, NULL, 2);     -- 34
SELECT REGEXP_REPLACE('a12 b34', '([a-z])([0-9]+)', '\2-\1');          -- 12-a 34-b
SELECT REGEXP_REPLACE('a1b2', '[0-9]');                                  -- ab
SELECT REGEXP_REPLACE('a1b2', '[0-9]', '#', 1, 2);                       -- a1b#
```

* Positions start at 1 and count Unicode code points. INSTR returns the start by default or the first position after the match with `return_option=1`. INSTR and SUBSTR select the first occurrence by default. `subexpr=0` selects the complete match and 1–9 select a capture.
* **Unqualified REGEXP_REPLACE replaces all matches by default** (`occurrence=0`). Use a positive occurrence for a single match. An omitted or NULL replacement deletes matches. Replacement text accepts up to 500 references `\1` through `\9` and `\\` for a literal backslash. Use `main.regexp_replace('aaa','a','b')` for DuckDB's first-match behavior (`baa`). Constant text options such as `'g'` in argument four also select DuckDB's native overload.
* `i` and `c` control case sensitivity (last wins, default sensitive), `n` lets a dot match a newline, `m` enables line anchors and `x` ignores unescaped whitespace outside character classes. A NULL `match_param` uses the defaults. Patterns are limited to 512 UTF-8 bytes.
* Empty strings follow Oracle NULL handling. NULL sources and explicit NULL numeric arguments return NULL. A NULL pattern returns NULL except in REPLACE, which retains the source. An empty replacement result becomes NULL.
* Matching uses DuckDB's RE2 engine. Pattern backreferences, lookaround, byte-level `\C` and Oracle session collation are unsupported. Unicode and alternative matching can differ from Oracle. Each execution thread caches up to four pattern and option combinations per expression. Matches are scanned without materializing a list.

See the [count tests](test/sql/oracle_regexp.test) and [search and replacement tests](test/sql/oracle_regexp_search.test).

## Analytics and reporting

The following queries use the same small sales table. A store can have multiple sales on its last day. The first query sums all those sales, then compares a store's total for the entire period with the total across all stores.

```sql
CREATE TABLE sales(store_id INTEGER, sold_on DATE, amount NUMBER(12,2), item VARCHAR2(30));
INSERT INTO sales VALUES
    (1, DATE '2026-01-01', 10, 'A'), (1, DATE '2026-01-02', 15, 'B'),
    (1, DATE '2026-01-02', 25, 'A'), (2, DATE '2026-01-03', 50, 'C');

SELECT store_id,
       SUM(amount) KEEP (DENSE_RANK LAST ORDER BY sold_on) AS latest_day_total,
       ROUND(100 * RATIO_TO_REPORT(SUM(amount)) OVER (), 2) AS share_pct,
       LISTAGG(DISTINCT item, ', ') WITHIN GROUP (ORDER BY item) AS items
FROM sales GROUP BY store_id ORDER BY store_id;
-- 1, 40.00, 50.00, A, B
-- 2, 50.00, 50.00, C

SELECT store_id, sold_on, item,
       LAST_VALUE(amount) IGNORE NULLS OVER (
           PARTITION BY store_id ORDER BY sold_on, item ROWS UNBOUNDED PRECEDING
       ) AS last_known,
       PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY amount)
           OVER (PARTITION BY store_id) AS store_median
FROM sales ORDER BY store_id, sold_on, item;

SELECT RANK(20) WITHIN GROUP (ORDER BY amount DESC) AS hypothetical_rank,
       DENSE_RANK(20) WITHIN GROUP (ORDER BY amount DESC) AS peer_rank
FROM sales;
```

| Oracle SQL | Behavior and limits |
| --- | --- |
| [RATIO_TO_REPORT](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/RATIO_TO_REPORT.html) | Uses a partition sum and DOUBLE division. A NULL measure or zero sum yields NULL. Materialize volatile expressions first. |
| [KEEP (DENSE_RANK FIRST or LAST)](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/FIRST.html) | Supports MIN, MAX, SUM, COUNT, AVG, STDDEV and VARIANCE as grouped or partitioned aggregates. Includes all ties. A NULL measure can win the rank. Multiple order keys support mixed directions and explicit NULL placement. Use deterministic measures and keys. |
| [LISTAGG](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/LISTAGG.html) | WITHIN GROUP accepts multiple keys and the analytic OVER form. DISTINCT uses DuckDB's aggregate ordering rules. In a grouped DISTINCT aggregate, order by the measure. The Oracle ON OVERFLOW clause and VARCHAR2 length ceiling are outside this subset. |
| [Value windows](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/NTH_VALUE.html) | LAG, LEAD, FIRST_VALUE, LAST_VALUE and NTH_VALUE accept IGNORE NULLS or RESPECT NULLS after the closing parenthesis. NTH_VALUE accepts FROM FIRST and FROM LAST. FROM LAST walks the current frame backwards and respects frame boundaries. |
| [PERCENTILE_CONT](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/PERCENTILE_CONT.html), [PERCENTILE_DISC](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/PERCENTILE_DISC.html) | Ordered-set percentiles also work with OVER. Use one sort key and a constant fraction between 0 and 1. Descending order is supported, including fraction zero. |
| [Hypothetical ranks](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/RANK.html) | RANK, DENSE_RANK, PERCENT_RANK and CUME_DIST accept WITHIN GROUP with a constant target per order key. Counts use a lexicographic filter. DENSE_RANK counts distinct key tuples. |
| [WIDTH_BUCKET](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/WIDTH_BUCKET.html) | Equal-width bins for numbers and datetimes. The first endpoint is inclusive and the second exclusive. Underflow is 0 and overflow is n+1. Supply a constant positive bucket count up to 2147483647. Extreme decimal differences or products exceeding signed 128-bit range can raise overflow. |
| [STDDEV](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/STDDEV.html), [VARIANCE](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/VARIANCE.html) | Both return 0 for one non-NULL observation and NULL for none. STDDEV_SAMP and VAR_SAMP retain their native semantics. |

Use `OVER ()` or `OVER (PARTITION BY ...)` for reporting ratios, KEEP, ordered LISTAGG and analytic percentiles. In KEEP and WITHIN GROUP, NULLs sort last for ascending keys and first for descending keys by default. In v1.0.2 the same defaults apply to regular windows and ORDER BY unless overridden. Specify NULLS FIRST or NULLS LAST explicitly where it matters.

For ordinary window aggregates, `ROWS` counts physical rows and `RANGE` uses the sort key's value. With an offset, `RANGE` requires one sort key. Use an interval for timestamp keys, for example `SUM(amount) OVER (PARTITION BY store_id ORDER BY sold_on RANGE BETWEEN INTERVAL '7' DAY PRECEDING AND CURRENT ROW)`. Both frame types support `UNBOUNDED PRECEDING` as a start and `UNBOUNDED FOLLOWING` as an end.

The examples cover common patterns such as [retrieving latest values](https://stackoverflow.com/questions/40404497/select-latest-row-for-each-group-from-oracle), [reporting percentages](https://stackoverflow.com/questions/65863143/oracle-sql-to-calculate-percentage) and [carrying a previous non-NULL value forward](https://stackoverflow.com/questions/74526145/oracle-sql-how-to-fill-null-value-with-data-from-most-recent-previous-date-that-is-not-null).

## Dates and intervals

**Choose the storage type when creating a table.** Use `ORACLE_DATE` to retain time through whole seconds. A column declared `DATE` still stores only the calendar day, including on insert from `SYSDATE`. Existing files and tables keep their physical types. Converting all DATE columns to seconds would double their uncompressed width from four to eight bytes and substantially increase date-only subtraction costs in [the storage comparison](benchmark/RESULTS.md). Use `CAST(value AS DATE)` or `TO_DATE` before inserting a fractional timestamp to discard subsecond digits. A direct DuckDB cast to `TIMESTAMP_S` can round instead.

```sql
CREATE TABLE visit (arrived ORACLE_DATE, elapsed INTERVAL DAY(4) TO SECOND(6));
INSERT INTO visit VALUES (TO_DATE('2024-02-29 23:30:00', 'YYYY-MM-DD HH24:MI:SS'),
                          INTERVAL '0 02:30:00' DAY TO SECOND);
SELECT arrived + elapsed, arrived + 1/24, arrived - TRUNC(arrived) FROM visit;
SELECT ADD_MONTHS(DATE '2024-02-29', 1), MONTHS_BETWEEN(DATE '2024-03-31', DATE '2024-02-29');
SELECT (SYSTIMESTAMP - SYSDATE) DAY(9) TO SECOND(6);
SELECT NUMTODSINTERVAL(1.5, 'HOUR'), TO_YMINTERVAL('P1Y2M');
```

* The ANSI `DATE 'YYYY-MM-DD'` literal and `::DATE` use day storage. SQL `CAST(... AS DATE)`, `TO_DATE`, `SYSDATE` and time-bearing date results use `TIMESTAMP_S`. The compatibility build treats explicit DuckDB `TIMESTAMP_S` values the same way. Native `TIMESTAMP` retains microseconds.
* Numeric offsets are days in both operand orders for addition and on the right for subtraction. TIMESTAMP plus a number yields a whole-second date. Two date operands give elapsed days, using DOUBLE when time is present. A difference involving TIMESTAMP yields an interval. A qualified difference `(a - b) DAY(p) TO SECOND(s)` rounds to the requested precision. `(a - b) YEAR(p) TO MONTH` compares calendar year and month fields.
* `ADD_MONTHS` preserves month ends. Adding a year-month interval to an invalid target day raises an error. `LAST_DAY` and `NEXT_DAY` preserve time. `NEXT_DAY` accepts English weekdays and always moves forward. `MONTHS_BETWEEN` uses a 31-day fractional month unless day numbers match or both dates are month ends.
* Calendar `TRUNC` and `ROUND` cover minutes, hours, days, weeks, months, quarters, years and centuries. Use `IW` for Monday weeks. `D` uses Sunday. The calendar is proleptic Gregorian. Date-only functions on instants use the session zone. TIMESTAMPTZ plus an interval works in UTC. The server clock, session-wide NLS settings, region identifiers and `WITH LOCAL TIME ZONE` storage are not emulated.
* See [format models](#format-models) for `TO_DATE`, `TO_CHAR` and `TRUNC`. Two-argument `TO_TIMESTAMP` continues to use the subset translatable to DuckDB's compiled `strptime` formats.
* SQL interval literals support YEAR through MONTH and DAY through SECOND, including subranges. Leading precision defaults to 2 and accepts up to 9. Fractional precision defaults to 6 and cannot exceed 6. The month count must fit a signed 32-bit integer. `NUMTOYMINTERVAL`, `NUMTODSINTERVAL`, `TO_YMINTERVAL` and `TO_DSINTERVAL` accept their respective numeric or SQL/ISO text inputs. The numeric conversions use native integer paths or DOUBLE.
* Both interval families share DuckDB's `INTERVAL` storage. Literal and qualified difference precisions are checked. Column declarations do not enforce the family or precision on subsequent writes. Nonzero month and day-time fields cannot be combined in Oracle interval addition or subtraction. Zero intervals have no family tag. Native interval comparisons, display, date-only integer arithmetic and DuckDB-specific interval syntax retain DuckDB behavior.

See Oracle's [datetime arithmetic matrix](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Data-Types.html), [interval literals](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Literals.html), [interval expressions](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Interval-Expressions.html), [ADD_MONTHS](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/ADD_MONTHS.html) and [MONTHS_BETWEEN](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/MONTHS_BETWEEN.html).

## Format models

The format and optional NLS argument to `TO_CHAR` and `TO_DATE` must be string literals. The build compiles each constant model before processing rows. Without a model, date input and text output follow DuckDB conventions. A double-quoted part of a datetime model represents literal text. Case controls English month and weekday names.

```sql
SELECT TO_CHAR(TO_DATE('20240229', 'YYYYMMDD'), 'YYYY"년" MM"월" DD"일"');
-- 2024년 02월 29일
SELECT TO_CHAR(DATE '2024-02-29', 'DAY', 'NLS_DATE_LANGUAGE=KOREAN');
-- 목요일
SELECT TO_CHAR(-1234.567, 'FM9G990D00MI', 'NLS_NUMERIC_CHARACTERS='',.''');
-- 1.234,57-
SELECT TRUNC(TO_DATE('2021-01-01', 'FXYYYY-MM-DD'), 'IW'), TRUNC('-123.45', 1);
-- 2020-12-28 00:00:00, -123.4
```

* Calendar models include `YYYY`, `YYY`, `YY`, `Y`, `RRRR`, `RR`, `MM`, `MON`, `MONTH`, `RM`, `DD`, `DDD`, `D`, `DY`, `DAY`, `J`, `HH24`, `HH12`, `HH`, `MI`, `SS`, `SSSSS`, `AM` and `PM`. Use `NLS_DATE_LANGUAGE` for American English (default), English or Korean. Sunday is day 1. The Julian day conversion uses DuckDB's proleptic Gregorian calendar.
* For input, `YY` uses the current century. `RR` and two-digit `RRRR` use Oracle's half-century rule. The default year and month come from the transaction's local timestamp, which requires ICU. The default day is 1. The default time is midnight. `FX` requires exact punctuation, whitespace and numeric widths. `FXFM` permits omitted leading zeros. Without `FX`, common separators can vary, punctuation can be omitted between full-width numbers, and trailing time fields can be omitted. Invalid calendar dates raise an error.
* Output also supports `Q`, `W`, `WW`, `IW`, `IYYY`, `IYY`, `IY`, `I`, `CC`, `SCC`, ordinal `TH` and fractional seconds `FF1` through `FF9`. `FF` defaults to six digits. Precision beyond the stored digits produces zeros. `FM` toggles padding. Use a timestamp to retain subsecond data.
* Fixed-point number models support `9`, `0`, `.`, `,`, `D`, `G`, `$`, `L` (default dollar), `B`, `S`, `MI`, `PR` and leading `FM`. The default decimal and group characters are `.,`. One `NLS_NUMERIC_CHARACTERS` assignment can override them for `D` and `G`. TO_CHAR also accepts basic hexadecimal and scientific output models. The formatter rounds at the displayed scale and fills overflow with `#`. Fixed-width decimals up to 38 digits keep their exact digits.
* Calendar `TRUNC` takes one unit. Valid groups are `CC/SCC`, `SYYYY/YYYY/YEAR/SYEAR/YYY/YY/Y`, `IYYY/IYY/IY/I`, `Q`, `MONTH/MON/MM/RM`, `WW`, `IW`, `W`, `DDD/DD/J`, `DAY/DY/D`, `HH/HH12/HH24` and `MI`. An ISO text literal with an alphabetic unit selects calendar truncation. A numeric literal, including numeric text, uses numeric truncation.

This is a subset of Oracle's [format models](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Format-Models.html) and [calendar truncation rules](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/ROUND-and-TRUNC-Date-Functions.html). Session-wide NLS configuration, historical calendar cutovers, time-zone identity on output, spelled numbers and per-row conversion masks are outside the supported subset.

## Empty strings and type conversion

The compatibility build applies these rules automatically. They affect writes, predicates, constraints and saved queries. Check SQL that relies on empty text being distinct from NULL before switching an application to this build.

```sql
SELECT '' IS NULL, '' = NULL, ' ' IS NULL;  -- true, NULL (unknown), false
SELECT NVL('', 'missing'), 'A' || NULL, NULL || NULL;  -- missing, A, NULL
SELECT '1.25' + 2, 1 = '1.4', 1 < '1.1';  -- 3.25, false, true
SELECT 1 UNION ALL SELECT '';  -- 1 and NULL
SELECT CAST(1 AS VARCHAR2(10)) UNION ALL SELECT '2';  -- both strings
```

* SQL character literals and empty text parameters become NULL. A space remains a character. `TRIM`, `LTRIM`, `RTRIM`, `SUBSTR`, `LPAD`, `RPAD`, `TRANSLATE` and `REPLACE` emit NULL for a zero-length result. A NULL replacement deletes the matched text. A NULL search string leaves the input unchanged. Empty configuration settings still work.
* Character `||` and binary `CONCAT` keep the non-null operand. Two NULLs give NULL. Non-character scalar values use DuckDB's text representation. Date formats, decimal padding and locale-specific Oracle NLS settings are outside this subset.
* With DuckDB's aggregate syntax, `LISTAGG(s ORDER BY i)` concatenates values without a delimiter. The aliases `string_agg` and `group_concat` keep their default comma. For all three names, an explicit NULL or empty delimiter contributes no characters.
* Positional `UNION`, `UNION ALL`, `INTERSECT`, `EXCEPT` and `MINUS` reject mixing text, numeric and temporal groups in the same position. Numeric widening uses native DuckDB types. Bare NULL adopts its peer's type. An explicit `CAST(NULL AS VARCHAR)` is still a character expression. Use explicit conversions when combining groups.
* Recursive CTEs bind the anchor first. An untyped NULL or `''` in the anchor defaults to VARCHAR so a recursive term can append text. Use a typed anchor such as `CAST(NULL AS INTEGER)` for numeric recursion.
* For arithmetic, comparisons, `IN` and `BETWEEN`, numeric character constants are converted at bind time. Signed decimal and exponent notation use a decimal point and support up to 18 digits after normalization. Two strings still compare as strings. Date offsets can use numeric text literals, including fractional days.
* Existing rows, file scans, appender writes and arbitrary string-producing functions do not undergo a blanket empty-text pass. Previously persisted empty text stays distinct from NULL. To normalize such values explicitly, use `CASE WHEN length(s) = 0 THEN NULL ELSE s END`. The expression `NULLIF(s, '')` cannot do that here because its second argument becomes NULL.
* Column-by-column text-to-number conversion retains DuckDB behavior. For example, comparing a VARCHAR column containing `'1.4'` directly with integer `1` can round the input. Use an explicit decimal scale such as `CAST(s AS NUMBER(12,2))` when fractional text is possible. Numeric SQL literals, decimal arithmetic, nondecimal formats and values outside the supported range can differ from Oracle.

See the Oracle SQL reference for [set operators](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/The-UNION-ALL-INTERSECT-MINUS-Operators.html), [implicit conversions](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Data-Type-Comparison-Rules.html), [nulls](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Nulls.html) and [concatenation](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Concatenation-Operator.html).

### CSV and Parquet input

SQL literal conversion runs before file access. The readers keep their native behavior in direct scans, `COPY FROM` and `INSERT ... SELECT`.

| Input | Default result for a VARCHAR column |
| --- | --- |
| CSV unquoted empty field or `""` | NULL |
| CSV `""` with `allow_quoted_nulls=false` | Zero-byte text |
| CSV empty field with `nullstr='NULL'` | Zero-byte text |
| CSV field containing two single quotes | Two literal quote characters |
| Parquet zero-byte UTF-8 value | Zero-byte text |
| Parquet null | NULL |
| A single space in either format | One space |

To normalize only the columns that need it, use a projection at load time. `strlen` returns the number of bytes, so this preserves spaces and multibyte characters.

```sql
INSERT INTO people (id, name)
SELECT id, CASE WHEN strlen(name) = 0 THEN NULL ELSE name END
FROM read_parquet('people.parquet');
```

See the [DuckDB CSV reader options](https://duckdb.org/docs/data/csv/overview) and [Parquet null encoding](https://parquet.apache.org/docs/file-format/nulls/).

## Verify

The [30-million-row comparison](benchmark/BENCHMARK_30M.md) covers the baseline and compatibility shells, including the complete [SQL pairs and timings](benchmark/scale30m.csv). See [scale30m.py](benchmark/scale30m.py) for data generation and replication.

The [updated 171-case report](benchmark/BENCHMARK_30M_RERUN.md) includes 23 join comparisons across up to seven tables of 30 million rows each, including range joins. Timed runs discard one full run per side. Fresh measurements live under `build/oracle/scale30m/warm1/` and `build/oracle/scale30m/joins/warm1/`.

Run the SQL tests from the repository root after building the compatibility shell and test extension. The [small OLAP cases](test/sql/oracle_small_values.test) check explicit expected rows for ties, missing values, monthly totals, multiple existence predicates, range joins and empty sets. The [hierarchy cases](test/sql/oracle_hierarchy_projection.test) also check which plans retain traversal order.

```sh
python build/oracle/test/unittest.py "extension/oracle_compat/test/sql/*.test"
```

For a separate comparison against stock DuckDB, put the baseline shell at `build/oracle/duckdb-baseline.exe` and the compatibility shell at `build/oracle/duckdb.exe`. The untimed check generates temporary databases and CSV/Parquet files with 30,000 fact rows and 30,000 rows per join input. It compares all 171 pairs using the same summaries or checksums as the benchmark. It scales cardinality bounds and handles the single-value case of `STDDEV` and `VARIANCE` in the A05 reference. It does not update the timing files.

```sh
python -X utf8 extension/oracle_compat/benchmark/scale30m.py --check
python -X utf8 extension/oracle_compat/benchmark/scale30m.py --check --cases "A05|J19|J2[5-7]"
python -X utf8 extension/oracle_compat/benchmark/scale30m.py --joins --check
python extension/oracle_compat/benchmark/compare.py build/oracle/duckdb.exe
```

The SQL tests check results, errors and selected physical plans. Upstream tests for empty strings, NULL-propagating concatenation, cross-group set operations and invalid `MINUS` assume standard DuckDB semantics. Run those checks with a standard DuckDB build. To measure conversion costs against a saved earlier compatibility shell, run `python extension/oracle_compat/benchmark/conversions.py <previous-shell> <current-shell>`.

`compare.py` alternates native and compatibility queries in each single-threaded CLI session, verifies matching results, and prints median wall times in milliseconds. It excludes data creation, preparation and warm-up. Both sides use the same build. The tree case compares equivalent cycle checks. The additional unchecked case measures the cost of supporting cycles relative to a simpler query for known acyclic data. See [the benchmark results](benchmark/RESULTS.md) for the separate cross-build comparison using `conversions.py`. These measurements cannot establish general performance parity.
