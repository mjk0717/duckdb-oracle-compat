# Oracle compatibility review for v1.0.4

The comparison starts from v1.0.2. The review covers the functions used by the compatibility extension and its reporting tests. Bare `NUMBER` still maps to `DECIMAL(18,3)`. Stored values, explicit casts, file readers and the regular DuckDB build retain their existing behavior.

## Reproduced differences and fixes

| SQL | v1.0.2 | v1.0.4 |
| --- | --- | --- |
| `LPAD(7,3,'0')` | Binder error | `007` |
| `RPAD(7,3,'0')` | Binder error | `700` |
| `LPAD(7::NUMBER,3,0)` | Binder error | `007` |
| `RPAD('a',3::BIGINT,'-')` | Binder error | `a--` |
| `LPAD('7',0)`, `RPAD('7',-1)` | Zero-byte string | SQL NULL |
| `LENGTH(1234)`, `INSTR(12345,3)` | Binder errors | 4 and 3 |
| `SUBSTR('abcdef',2.9,2.9)` | Binder error | `bc` |
| `REPLACE(121,1,2)`, `TRANSLATE(121,1,2)` | Binder errors | `222` |
| `TRANSLATE('aaa','xa','x')` | Zero-byte string | SQL NULL |
| `TO_CHAR(123.45::NUMBER)` | `123.450` | `123.45` |
| `REGEXP_COUNT(123::NUMBER,'0')` | 3 | 0 |
| `GREATEST('2',10)`, `LEAST('2',10)` | Integer 10 and 2 | Text `2` and `10` |
| `GREATEST(1,'1.4')`, `LEAST(2,'1.7')` | 1 and 2 | 1.4 and 1.7 |
| `LENGTH(TRIM(CHR(12288)))` | NULL | 1 |
| `TRIM(BOTH 'xy' FROM 'xyabcxy')` | `abc` | Error for a multi-character trim argument |

[LPAD](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/LPAD.html) and [RPAD](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/RPAD.html) accept a numeric source or pad character and still default to a space. A NULL argument, an empty source or fill string, or a nonpositive target length yields NULL. Both functions truncate an overlong source from the right. The vector executor checks the length before building the pad. Positive lengths reuse the native padding implementation.

### Conversion scope

* Unqualified positional calls to supported built-ins select conversions during binding. This includes LENGTH and its B/C/4 forms, UPPER, LOWER, INITCAP, their single-argument NLS aliases, ASCII, ASCIISTR, UNISTR, TRIM, LTRIM, RTRIM, SUBSTR and INSTR variants, REPLACE, TRANSLATE, LPAD and RPAD. Native list overloads and qualified user functions remain available.
* Numeric positions and lengths truncate fractional digits toward zero. Integer-valued text columns use the native integer cast. The target length of a pad must fit a signed 32-bit integer.
* Unformatted [TO_CHAR](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/TO_CHAR-number.html), TO_NCHAR and the affected text arguments use significant decimal digits. The formatter writes a fixed-point value into a bounded buffer once. This also applies to numeric text arguments in the five REGEXP functions. An explicit `CAST(7 AS NUMBER)::VARCHAR2` still yields `7.000`. Use a format model to request trailing zeros.
* Default [TRIM](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/TRIM.html), LTRIM and RTRIM remove ordinary spaces. To remove an ideographic space explicitly, use `TRIM(CHR(12288) FROM value)`. The FROM form accepts [one trim character](https://docs.oracle.com/en/error-help/db/ora-30001/). The separate LTRIM and RTRIM functions still accept character sets.
* [GREATEST](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/GREATEST.html) and [LEAST](https://docs.oracle.com/en/database/oracle/oracle-database/26/sqlrf/LEAST.html) use the first argument's comparison domain for mixed text and numeric literals. An explicit cast is recommended for mixed-type columns.

## Changes deferred after code review

The costs below are estimates from the execution paths. This release has no new timing measurements. These restrictions apply to the listed cases. The functions remain available for supported inputs.

| Affected operation | Remaining difference and reason for deferral | Approach to evaluate |
| --- | --- | --- |
| LPAD and RPAD on wide or combining characters | The native engine counts Unicode code points. Oracle display width can depend on the character set. A display-width lookup for every character would also affect current text columns. | Use a separate width-aware mode with a proven ASCII fast path and an explicit character-set policy. |
| LPAD, RPAD, SUBSTR and INSTR with fractional **text columns** for counts or positions | Native integer casts can round fractional text. Parsing the column to a decimal, truncating it and casting again would introduce extra vector passes. Numeric inputs and ordinary numeric literals are handled directly. | Use integer columns or a single parser that validates and truncates in the same pass. |
| GREATEST and LEAST with mixed numeric and text columns | Converting a numeric column to text or parsing every text row could widen comparisons and disable existing optimizations. A numeric column paired with a fractional text literal can still round the literal. | Pick a comparison type at ingestion or use explicit casts. Specialize only after the input bounds are known. |
| BINARY_FLOAT, BINARY_DOUBLE and temporal arguments to text functions | Native casts can display `7.0` or an ISO date. Full Oracle session formatting would require per-value formatting, locale handling and possibly calendar conversion. | Use an explicit TO_CHAR model when exact output is required. |
| Decimal formatting in general concatenation, NVL and other implicit conversions | Changing all casts to VARCHAR would also change unrelated operators, storage projections and ordinary DuckDB queries. For example, `7::NUMBER || 'X'` retains the stored scale. | Use `TO_CHAR(7::NUMBER) || 'X'` to opt in. Keep implicit formatting local to selected functions. |

The [v1.0.2 review](COMPATIBILITY-v1.0.2.md) lists the other open items, including physical DATE storage, high precision NUMBER, NLS, dynamic masks, file normalization, advanced JSON and reporting operators.

## Verification scope

* [New SQL tests](test/sql/oracle_v104.test) cover literal and column arguments, typed NULLs, empty strings, truncation, mixed validity across 8,192 rows, prepared statement reuse, multibyte strings, decimal widths, explicit casts and function qualification.
* The existing [SQL suite](test/sql) also checks conditional functions, date and interval arithmetic, conversion errors, time zones, regular expressions, grouping, ranking, window frames, joins, hierarchies, JSON, sequences and raw values. SYS_GUID returned 16 bytes, a 32-character hexadecimal representation and 1,000 distinct values in the sample.
* An independent calculation checked 10,000 seeded text rows and 6,144 fixed-point rows across six decimal types. LPAD and RPAD matched the expected code-point results. Unformatted TO_CHAR also matched the decimal cases.
* Tests use documented examples, fixed expectations and DuckDB reference expressions. The review does not claim exhaustive coverage or a live Oracle comparison.

```sh
python build/oracle/test/unittest.py "extension/oracle_compat/test/sql/*.test" --workers 1
python extension/oracle_compat/benchmark/scale30m.py --check
```
