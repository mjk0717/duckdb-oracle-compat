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

## Scope

| Input | DuckDB representation | Limits |
| --- | --- | --- |
| `NUMBER(p)`, `NUMBER(p,s)` | `DECIMAL(p,s)` | `1 <= p <= 18`, `0 <= s <= p`. Omitted scale defaults to zero. |
| `VARCHAR2(n)`, `NVARCHAR2(n)` | `VARCHAR` | Positive length required. As with DuckDB `VARCHAR(n)`, the size is not enforced on writes. No BYTE/CHAR qualifiers or national character set conversion. |
| `BINARY_FLOAT`, `BINARY_DOUBLE` | `FLOAT`, `DOUBLE` | Native DuckDB floating-point behavior. |
| `NVL(x, y)` | `COALESCE(x, y)` | DuckDB type resolution and short-circuit evaluation. |
| `NVL2(x, y, z)` | `CASE WHEN x IS NOT NULL THEN y ELSE z END` | DuckDB type resolution and evaluation. |
| `DUAL` | System view | One row with `DUMMY = 'X'`. A local table can shadow it. |

The parser converts unqualified `NVL` and `NVL2` calls directly to expression nodes, referencing each argument once. These names take precedence over user functions in the compatibility build. Use schema-qualified names for custom functions. Type constructors run at bind time. Tables store native DuckDB types. SQL referring to compatibility names needs this build when it is parsed and bound.

DuckDB's empty strings, implicit casts, date behavior and decimal arithmetic are unchanged. Bare `NUMBER` has no single fixed scale, and precision 19 through 38 would use 128-bit storage. Both forms are rejected. Calculations on supported columns may still widen under DuckDB's normal arithmetic rules.

## Verify

Run from the repository root after building the compatibility shell.

```sh
python build/oracle/test/unittest.py extension/oracle_compat/test/sql/oracle_compat.test
python extension/oracle_compat/benchmark/compare.py build/oracle/duckdb.exe
```

The SQL test compares physical plans and results with native expressions. The benchmark alternates native and compatibility queries in each single-threaded CLI session, verifies matching results, and prints median wall times in milliseconds. It tests small statements both directly and with `PREPARE`, then an in-memory aggregation over two million rows. It excludes data creation, preparation and warm-up. Both sides use the same build. These measurements cannot establish general performance parity.
