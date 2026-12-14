"""Date and interval cases for the Oracle compatibility CLI benchmark."""

from conversions import main

SETUP = """
SET threads=1;
SET enable_progress_bar=false;
CREATE TABLE items AS
SELECT i, d, d::timestamp_s AS s, d::timestamp AS t, i%60 AS n
FROM (
    SELECT i, make_date(2000 + i%20, 1+i%12, 1+i%27) AS d
    FROM range(1000000) t(i)
);
"""

# The reference query uses explicit equivalents on the same set of dates (days 1 to 27).
# The last two rows compare storage choices for a date-only workload.
CASES = [
    ("numeric control", "SELECT sum(i+1) FROM items"),
    ("DATE + integer", "SELECT sum(epoch(d+1)) FROM items"),
    ("DATE - DATE", "SELECT sum(d-DATE '2000-01-01') FROM items"),
    ("fractional day", "SELECT sum(epoch(d+INTERVAL 12 HOUR)) FROM items", "SELECT sum(epoch(d+0.5)) FROM items"),
    ("DATE + hour", "SELECT sum(epoch(d+INTERVAL '1' HOUR)) FROM items"),
    ("TIMESTAMP + day", "SELECT sum(epoch(t+INTERVAL '1' DAY)) FROM items"),
    ("TIMESTAMP + month", "SELECT sum(epoch(t+INTERVAL '1' MONTH)) FROM items"),
    ("ADD_MONTHS", "SELECT sum(epoch(d+INTERVAL 1 MONTH)) FROM items", "SELECT sum(epoch(add_months(d,1))) FROM items"),
    (
        "NUMTODSINTERVAL",
        "SELECT sum(epoch(to_seconds(n))) FROM items",
        "SELECT sum(epoch(numtodsinterval(n,'SECOND'))) FROM items",
    ),
    ("scale interval", "SELECT sum(epoch(n*INTERVAL 1 SECOND)) FROM items"),
    (
        "storage filter",
        "SELECT sum(i) FROM items WHERE d>=DATE '2010-01-01'",
        "SELECT sum(i) FROM items WHERE s>=TIMESTAMP_S '2010-01-01'",
    ),
    (
        "storage day diff",
        "SELECT sum(d-DATE '2000-01-01')::BIGINT FROM items",
        "SELECT sum(s-DATE '2000-01-01')::BIGINT FROM items",
    ),
]

if __name__ == "__main__":
    main(SETUP, CASES)
