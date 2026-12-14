# Oracle SQL compatibility

This opt-in build lets the local DuckDB engine execute a subset of Oracle SQL. It requires no Oracle server or client. A normal DuckDB build does not register these names.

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
| `NUMBER(p)`, `NUMBER(p,s)` | `DECIMAL(p,s)` | `1 <= p <= 18`, `0 <= s <= p`. Omitted scale defaults to zero. |
| `VARCHAR2(n)`, `NVARCHAR2(n)` | `VARCHAR` | Positive length required. As with DuckDB `VARCHAR(n)`, the size is not enforced on writes. No BYTE/CHAR qualifiers or national character set conversion. |
| `BINARY_FLOAT`, `BINARY_DOUBLE` | `FLOAT`, `DOUBLE` | Native DuckDB floating-point behavior. |
| `NVL(x, y)` | `COALESCE(x, y)` | DuckDB type resolution and short-circuit evaluation. |
| `NVL2(x, y, z)` | `CASE WHEN x IS NOT NULL THEN y ELSE z END` | DuckDB type resolution and evaluation. |
| `DECODE(x, search, result, ... [, default])` | Null-safe `CASE` | First match wins, NULL matches NULL, and omitted defaults yield NULL. DuckDB type resolution applies. One- and two-argument calls keep their existing behavior. |
| `MINUS`, `MINUS ALL` | `EXCEPT`, `EXCEPT ALL` | Query blocks, including nested queries. |
| `ROWNUM` | Input limit or `row_number() OVER ()` | One-based projection. Filters support a literal or parameter with `<`, `<=`, `=`, `>`, `>=` and top-level AND. The input limit precedes aggregation and final sorting. Sort in an inline view to get the top rows by a particular key. |
| `SYSDATE`, `SYSTIMESTAMP` | Local timestamp truncated to seconds, timestamp with time zone | DuckDB transaction time and session time zone. Local time uses ICU. Real columns take precedence. |
| `DUAL` | System view | One row with `DUMMY = 'X'`. A local table can shadow it. |

The parser converts unqualified `NVL`, `NVL2` and multi-argument `DECODE` calls directly to expression nodes. These names take precedence over user functions in the compatibility build. Use schema-qualified names for custom functions. Type constructors run at bind time. Tables store native DuckDB types. SQL referring to compatibility names needs this build when it is parsed and bound.

The query translator runs only after the native grammar fails. It uses tokens and query blocks, and binds anonymous parameters in their original order. A translated statement needs another parser pass. For repeated statements, use prepared queries. Error locations can refer to generated SQL. Use DuckDB parameter syntax. This subset does not implement PL/SQL or arbitrary Oracle statements.

Hierarchy execution materializes the input once and tracks a list of row identifiers per path. A recursive join runs for each depth. Deep chains can require quadratic path work, and branching graphs can have many paths to a single node. Use selective roots and a depth bound in `CONNECT BY` where appropriate. Sibling order, display paths, leaf and cycle flags add work. Simple depth aggregates without filters or trailing clauses skip the final join and sort.

DuckDB's empty strings, implicit casts, date behavior and decimal arithmetic are unchanged. Bare `NUMBER` has no single fixed scale, and precision 19 through 38 would use 128-bit storage. Both forms are rejected. Calculations on supported columns may still widen under DuckDB's normal arithmetic rules.

## Verify

Run from the repository root after building the compatibility shell.

```sh
python build/oracle/test/unittest.py "extension/oracle_compat/test/sql/*.test"
python extension/oracle_compat/benchmark/compare.py build/oracle/duckdb.exe
```

The SQL tests check results, errors and selected physical plans. Two upstream parser tests (`recovery_rules/statements.test` and `syntax_error_equivalence.test`) deliberately expect `MINUS` to fail. Run those negative checks with a standard DuckDB build.

The benchmark alternates native and compatibility queries in each single-threaded CLI session, verifies matching results, and prints median wall times in milliseconds. It excludes data creation, preparation and warm-up. Both sides use the same build. The tree case compares equivalent cycle checks. The additional unchecked case measures the cost of supporting cycles relative to a simpler query for known acyclic data. These measurements cannot establish general performance parity.
