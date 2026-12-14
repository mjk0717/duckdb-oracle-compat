"""Compare constant Oracle format models with the prior CLI or a matching built-in expression."""

from conversions import main

SETUP = """
SET threads=1;
SET enable_progress_bar=false;
CREATE TABLE items AS
SELECT d, ts, n, strftime(d,'%Y%m%d') AS compact, strftime(d,'%Y-%m-%d') AS iso,
       strftime(ts,'%Y-%m-%d %H:%M:%S') AS clock, strftime(d,'%y%m%d') AS short_year
FROM (
    SELECT d, d::timestamp + i*INTERVAL 1 SECOND AS ts, (i+0.25)::DECIMAL(12,2) AS n
    FROM (SELECT i, make_date(2000 + i%20, 1+i%12, 1+i%27) AS d FROM range(1000000) t(i))
);
"""

# Dates between 2000 and 2019 have the same RR and DuckDB %y expansion in 1950..2049.
CASES = [
    ("date control", "SELECT sum(year(d)) FROM items"),
    ("TO_DATE compact", "SELECT sum(epoch(to_date(compact,'YYYYMMDD'))) FROM items"),
    ("TO_DATE separated", "SELECT sum(epoch(to_date(iso,'YYYY-MM-DD'))) FROM items"),
    ("TO_DATE time", "SELECT sum(epoch(to_date(clock,'YYYY-MM-DD HH24:MI:SS'))) FROM items"),
    ("TO_CHAR date", "SELECT sum(hash(to_char(d,'YYYYMMDD'))) FROM items"),
    ("TO_CHAR time", "SELECT sum(hash(to_char(ts,'YYYY-MM-DD HH24:MI:SS'))) FROM items"),
    ("TRUNC month", "SELECT sum(epoch(trunc(ts,'MM'))) FROM items"),
    ("TRUNC number", "SELECT sum(trunc(n,1)) FROM items"),
    (
        "RR date",
        "SELECT sum(epoch(to_date(short_year,'YYMMDD'))) FROM items",
        "SELECT sum(epoch(to_date(short_year,'RRMMDD'))) FROM items",
    ),
    (
        "FMDay",
        "SELECT sum(hash(strftime(d,'%A'))) FROM items",
        "SELECT sum(hash(to_char(d,'FMDay'))) FROM items",
    ),
    (
        "grouped decimal",
        "SELECT sum(hash(printf('%,.2f',n))) FROM items",
        "SELECT sum(hash(to_char(n,'FM999,990.00'))) FROM items",
    ),
]

if __name__ == "__main__":
    main(SETUP, CASES)
