# Oracle SQL compatibility review for v1.0.2

This review covers the SQL differences identified in the v1.0.1 reporting workload. It describes the opt-in engine and the Windows x64 JDBC release. Bare `NUMBER` stays at `DECIMAL(18,3)` by request. The default DuckDB build keeps its own SQL semantics.

## Changes that affect existing queries

| Expression or clause | Result in v1.0.2 |
| --- | --- |
| `GREATEST(1, NULL)`, `LEAST(1, NULL)` | NULL. A NULL in any input remains NULL even if a later argument has a value. The hierarchy and ROWNUM rewrites handle their own NULL bounds. |
| `SUBSTR('abc', 0, 2)`, `SUBSTR('abc', 2, -1)` | `ab` and NULL. A negative start before the beginning returns NULL. The shared substring implementation also affects DuckDB's `substring` spelling. |
| `MOD(7,0)`, `MOD(12.34,0)` | The dividend. The integral and fixed-point kernels reuse the existing zero branch. This also affects the shared `%` implementation. For floating-point divisors, only constant zero is specialized under the default IEEE setting. |
| `1/0` | A constant zero divisor raises a division-by-zero error. This specialization can also affect explicit floating-point constants. A varying divisor retains DuckDB's IEEE behavior by default. |
| `ORDER BY x DESC`, including windows | NULLs first by default. Ascending keys use NULLs last. Explicit clauses and an explicit connection setting take priority. |
| `JSON_VALUE(doc, '$.name')` | The single-path string result has no JSON quotes. An empty string, JSON null, object or array returns SQL NULL. |
| `FROM t PARTITION(p)`, `FROM t SUBPARTITION(p)` | Parser error. The previous interpretation as a column alias could scan every row. For an intentional alias, write `FROM t AS partition(p)`. |
| `seq.NEXTVAL`, `seq.CURRVAL` | Unresolved two- or three-part names bind to DuckDB sequences. Existing columns win. Use one reference per row. Repeated NEXTVAL calls can increment the sequence more than once per row. |

## Supported forms and limits

| Area | Support |
| --- | --- |
| [TO_NUMBER](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/TO_NUMBER.html) | Numeric input keeps its native type. A plain text literal uses its fractional digits and exponent up to scale 18. A text column without a model uses `DECIMAL(18,3)`. A constant model selects the scale. Up to 18 decimal digits or 14 hex digits fit the fast signed 64-bit path. Model parsing handles decimal/group separators, signs, dollar amounts and a single `NLS_NUMERIC_CHARACTERS` assignment. Invalid formatted input raises an error. |
| Conversion errors | `DEFAULT NULL ON CONVERSION ERROR` works for TO_NUMBER, TO_DATE, TO_TIMESTAMP, TO_TIMESTAMP_TZ and the binary float conversions. A source-expression error still propagates. [VALIDATE_CONVERSION](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/VALIDATE_CONVERSION.html) accepts a literal, bind parameter or simple column and treats NULL as valid. The supported targets are NUMBER, DATE, TIMESTAMP, BINARY_FLOAT and BINARY_DOUBLE. Results reflect the supported target ranges. |
| [Format models](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Format-Models.html) | TO_NCHAR uses the TO_CHAR path. TO_CHAR adds hex X/x with optional FM or leading zero, and single-leading-digit scientific output such as `FM9.00EEEE`. TO_TIMESTAMP accepts text with the native default or a constant model, including FF1 through FF9. Parsing uses native fractional-second directives and does not enforce every Oracle digit-width rule. |
| [Time zones](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/FROM_TZ.html) | TO_TIMESTAMP_TZ accepts a native string or a model ending in TZH:TZM. FROM_TZ handles a literal offset or ICU region. SYS_EXTRACT_UTC returns the UTC wall clock. SESSIONTIMEZONE reads the session setting. DBTIMEZONE returns `+00:00` as a compatibility convention for UTC instant storage. The original per-value time zone is lost. |
| [Position and length](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/INSTR.html) | INSTR accepts a start position and occurrence, including backward searches and overlaps. INSTRB, SUBSTRB and LENGTHB count UTF-8 bytes. SUBSTRB replaces incomplete character fragments with spaces. C and 4 variants use Unicode code points. Numeric and temporal SUBSTR input uses the native text cast. |
| Text and raw data | Two-argument REPLACE removes occurrences. LPAD and RPAD default to a space. INITCAP uses Unicode letter and number categories. NLS_UPPER, NLS_LOWER and NLS_INITCAP accept one argument. COMPOSE uses NFC. ASCIISTR and UNISTR handle UTF-16 surrogate pairs. HEXTORAW and RAWTOHEX target byte strings. SYS_GUID produces a 16-byte UUID. |
| Expressions and environment | LNNVL recognizes false and unknown. NANVL handles binary floating-point NaN. BITAND truncates toward zero in the signed 64-bit range. TO_BINARY_FLOAT and TO_BINARY_DOUBLE use native casts. SYS_CONTEXT supports literal USERENV keys CURRENT_SCHEMA, DB_NAME, CURRENT_USER, SESSION_USER and AUTHENTICATED_IDENTITY using local database metadata. |
| Grouping and selection | SELECT UNIQUE uses DISTINCT. STATS_MODE uses mode. APPROX_MEDIAN and [APPROX_PERCENTILE](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/APPROX_PERCENTILE.html) use approx_quantile. A descending key maps p to 1−p. Approximation and tie results can differ from Oracle. Use one percentile and one key. |
| JSON and quoting | JSON_VALUE supports RETURNING through TRY_CAST. JSON_QUERY uses native extraction for a single path. JSON_OBJECT accepts key/value pairs using VALUE. Native JSON path and malformed-document errors still apply. Alternative quoting supports paired delimiters and single-byte ASCII delimiters such as `q'[it's valid]'`. |

```sql
SELECT TO_NUMBER('1.234,50', '9G999D99', 'NLS_NUMERIC_CHARACTERS='',.''') FROM dual;
SELECT TO_DATE('20230229' DEFAULT NULL ON CONVERSION ERROR, 'YYYYMMDD') FROM dual;
SELECT VALIDATE_CONVERSION('20240229' AS DATE, 'YYYYMMDD') FROM dual;
SELECT SYS_EXTRACT_UTC(FROM_TZ(TIMESTAMP '2026-12-15 12:00:00', '+09:00')) FROM dual;
```

## Deferred for performance review

These are code-path assessments. No timing results or speedup claims are implied. The release checks values and driver behavior. A candidate should keep unaffected statements on their existing path and avoid repeated parsing, per-row materialization or unbounded intermediate state.

| Deferred behavior | Expected cost or correctness risk | Lower-cost direction to evaluate |
| --- | --- | --- |
| NUMBER precision 19–38, negative scale, scale above precision, full Oracle numeric range and 128-bit BITAND | Wider arithmetic and rescaling increase work in joins, sums and casts. Bare NUMBER is separately excluded by request. | Specialize explicit declarations only. Retain 64-bit operations when bounds prove they fit. Use native DECIMAL explicitly for wider values today. |
| Automatic VARCHAR-column to numeric comparisons | Parsing arbitrary text as a decimal per row can disable pushdown and change join keys. A VARCHAR column containing `'1.4'` can still compare equal to integer 1. | Convert once during ingestion or use an explicit decimal scale on the affected expression. Preserve literal-side folding. |
| Column denominators in division and floating MOD | Testing each denominator for zero adds a branch to the IEEE loop. Floating-point literals also need original-type information to distinguish native binary semantics from NUMBER division. | Specialize with type information before implicit casts and prove a nonzero domain from statistics. |
| Physical DATE with seconds, VARCHAR2 length limits and BYTE/CHAR size qualifiers | Changing DATE storage widens keys. Enforcing byte or character limits scans input on writes and may require decoding UTF-8. VARCHAR2(n) remains a type alias. | Use ORACLE_DATE for second-resolution values. Attach validation to the declared target at write time only. |
| Global empty-string normalization for file scans, expressions and writes | Inspecting every VARCHAR vector adds work even for unrelated scans, including Parquet dictionary data. | Keep native readers. Normalize selected columns at ingestion as described in the [reader notes](README.md#csv-and-parquet-input). |
| Per-row masks, ALTER SESSION NLS, NLSSORT, locale-aware comparisons and implicit date rendering | Repeated model compilation, collation keys and session-dependent planning can affect filters and sorts. | Bind constant models and cache a bounded number of repeated models. Keep collation keys local to the requested order. |
| General DEFAULT expressions and arbitrary VALIDATE_CONVERSION expressions | A CASE rewrite can evaluate a volatile or costly source twice. A generic TRY wrapper can re-run a failed vector and hide errors in the source. | Pass conversion status and values together through a native operator. Evaluate fallback expressions only for failed rows. |
| Full time-zone identity and TO_CHAR TZH:TZM, TZR and TZD | A DuckDB instant cannot reconstruct the input region. A second per-row ICU conversion can return the session offset instead. | Store the original region or offset explicitly and format in one calendar pass. |
| [LISTAGG overflow handling](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/LISTAGG.html) | Concatenating the entire group and then trimming it retains oversized strings and can split a value. | Bound state by byte length and track omitted elements during ordered aggregation. |
| FETCH FIRST WITH TIES, FETCH PERCENT, GROUP_ID | Rewriting to rank or count windows can replace a Top-N plan with a full sort or materialization. Duplicate grouping sets need identity beyond GROUPING_ID. | Extend Top-N boundary handling and expose grouping-set identity in the aggregate. |
| MODEL, MATCH_RECOGNIZE and partitioned outer joins | Iterative cells, row-pattern state or a partition cross product can multiply work and memory. | Plan bounded partition-local operators with explicit cardinality estimates. |
| JSON_ARRAYAGG, JSON_TABLE, XMLTABLE and full SQL/JSON options | Building lists and reserializing entire groups or repeatedly parsing documents can allocate multiple copies and multiply rows. | Stream ordered aggregate output and project requested paths from one parsed document. |
| Pattern backreferences and lookaround | Switching away from RE2 can introduce unbounded backtracking in long strings. | Preserve the linear-time engine and specialize only provably bounded patterns. |
| [Sequence reuse in a row](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/Sequence-Pseudocolumns.html) | Sharing volatile results across projections and filters can change evaluation order or require extra state. | Bind a common producer per sequence and query block only for repeated references. |

## Other semantic boundaries

* Physical partition selection needs a mapping between Oracle partition names and DuckDB storage. Use a real partition-key predicate. The engine rejects ambiguous partition clauses to prevent unfiltered results.
* [ORA_HASH](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/ORA_HASH.html) remains unavailable. Native DuckDB hashes cannot guarantee matching Oracle bucket assignments. A verified algorithm and reference vectors are needed.
* Oracle ROWID encoding, server identity, PL/SQL, XML storage and database administration are outside this local SQL layer. This review does not establish complete Oracle conformance. There was no live Oracle instance in the verification loop.

## Reproduction

Run from the repository root after building the opt-in engine and test extension. The second command compares small data sets without timing queries.

```sh
python build/oracle/test/unittest.py "extension/oracle_compat/test/sql/*.test" --workers 1
python extension/oracle_compat/benchmark/scale30m.py --check
```

The [v1.0.2 SQL tests](test/sql/oracle_v102.test) include mixed NULL vectors, multibyte boundaries, invalid input, decimal scale, offset conversion, partition rejection and real columns named like sequence pseudocolumns.
