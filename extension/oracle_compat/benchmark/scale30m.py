"""Reproduce the cross-build 30M-row Oracle compatibility measurements from the repository root."""

import argparse
import csv
import json
import re
import statistics
import subprocess
import time
from pathlib import Path
from tempfile import TemporaryDirectory

N = 30_000_000
BASE = Path("build/oracle/duckdb-baseline.exe")
CURRENT = Path("build/oracle/duckdb.exe")
DATA_DIR = Path("build/oracle/scale30m")
DB = DATA_DIR / "facts.duckdb"
# Keep measurements made before the full H02 warm-up out of resumptions and exports.
OUT = DATA_DIR / "warm1"
SETTINGS = """
SET threads=8;
SET memory_limit='6GB';
SET enable_progress_bar=false;
SET TimeZone='UTC';
SET preserve_insertion_order=true;
"""


def fixture(rows, directory):
    return f"""
CREATE TABLE f AS WITH src AS (
 SELECT i::INTEGER AS id, (i%1000)::INTEGER AS g, (i//1000%80)::INTEGER AS p,
        (i%97)::INTEGER AS v, (i%97+0.25)::DECIMAL(12,2) AS n,
        make_date(2000+i%20,1+i%12,1+i%27) AS d,
        chr((65+i%26)::INTEGER) AS c
 FROM range(1,{rows+1}) r(i)
), generated AS (
 SELECT *, IF(id%7=0,NULL,v) AS x,
        CASE WHEN id%13=0 THEN NULL WHEN id%17=0 THEN ' ' WHEN id%11=0 THEN 'x'
             ELSE ' '||c||'x ' END AS s,
        (d::TIMESTAMP + (id%86400)*INTERVAL 1 SECOND) AS t
 FROM src
)
SELECT *, t::TIMESTAMP_S AS dt, (d::TIMESTAMP_S) AS midnight,
       strftime(d,'%Y%m%d') AS ymd, strftime(d,'%y%m%d') AS yy,
       strftime(d,'%Y-%m-%d') AS iso, strftime(t,'%Y-%m-%d %H:%M:%S') AS stamp
FROM generated;
CREATE TABLE dim AS SELECT i::INTEGER k, (i%3)::INTEGER flag FROM range(0,900) r(i);
CREATE TABLE org AS SELECT id, IF(j=0,NULL,id-j+(j-1)//3) AS mgr,
    c AS nm FROM (SELECT id,(id-1)%10 AS j,c FROM f);
CREATE VIEW file_rows AS SELECT id,CASE WHEN id%11=0 THEN NULL WHEN id%7=0 THEN ''
   WHEN id%5=0 THEN ' ' ELSE c END AS txt FROM f;
COPY file_rows TO '{directory}/text.csv' (FORMAT CSV, HEADER, FORCE_QUOTE (txt));
COPY file_rows TO '{directory}/text.parquet' (FORMAT PARQUET, COMPRESSION SNAPPY);
CHECKPOINT;
"""


def cli(shell, sql, create=False, timeout=900, db=None):
    command = [str(shell), "-no-init", "-no-agent", "-batch", "-csv", "-noheader", "-bail"]
    if not create:
        command += ["-readonly"]
    return subprocess.run(
        command + [str(db or DB)], input=SETTINGS + sql + "\n", encoding="utf8", capture_output=True, timeout=timeout
    )


def create_database(sql):
    DB.parent.mkdir(exist_ok=True, parents=True)
    if DB.exists():
        raise FileExistsError(f"Use the existing data in {DB.parent} or choose a fresh output directory")
    started = time.perf_counter()
    result = cli(BASE, sql, True)
    if result.returncode:
        raise RuntimeError(result.stderr)
    print(f"Generated in {time.perf_counter()-started:.2f} s", flush=True)


def create_data():
    create_database(fixture(N, DATA_DIR))
    check = cli(
        BASE,
        "SELECT count(*),min(id),max(id),sum(id),count(x),count(s) FROM f; SELECT count(*),count(*)-count(mgr) FROM org; SELECT count(*),count(txt),countif(strlen(txt)=0),countif(txt=' ') FROM file_rows;",
    )
    print(check.stdout, check.stderr)
    if check.returncode or check.stdout.split(',')[0] != str(N):
        raise RuntimeError("Fixture count check failed")


# id, label, reference SQL, candidate SQL, scope
CASES = {}


def pair(key, name, a, b=None, scope="30M"):
    assert key not in CASES
    CASES[key] = (name, a, b or a, scope)


def agg(key, name, a, b=None):
    pair(key, name, f"SELECT {a} FROM f", f"SELECT {b or a} FROM f")


def keyhash(expr):
    return f"sum(hash({expr}))"


def hashed(key, name, a, b=None):
    agg(key, name, keyhash(a), keyhash(b or a))


agg("B01", "Integer scan and aggregation", "sum(id+1),sum(x)")
pair("B02", "GROUP BY control", "SELECT sum(z) FROM (SELECT g,sum(v) z FROM f GROUP BY g) q")
agg(
    "B03",
    "NUMBER(p), NUMBER(p,s)",
    "sum(v::DECIMAL(9)),sum(n::DECIMAL(12,2))",
    "sum(v::NUMBER(9)),sum(n::NUMBER(12,2))",
)
agg(
    "B04",
    "VARCHAR2, NVARCHAR2",
    "sum(length(v::VARCHAR(10))),sum(length(c::VARCHAR(4)))",
    "sum(length(v::VARCHAR2(10))),sum(length(c::NVARCHAR2(4)))",
)
agg("B05", "BINARY_FLOAT, BINARY_DOUBLE", "sum(v::FLOAT),sum(n::DOUBLE)", "sum(v::BINARY_FLOAT),sum(n::BINARY_DOUBLE)")
agg("B06", "NVL with a numeric string", "sum(coalesce(x,42))", "sum(nvl(x,'42'))")
agg("B07", "NVL2 NULL branch", "sum(CASE WHEN x IS NOT NULL THEN v ELSE -1 END)", "sum(nvl2(x,v,-1))")
agg(
    "B08",
    "DECODE with equal NULLs",
    "sum(CASE WHEN x IS NULL THEN 1 WHEN x IS NOT DISTINCT FROM 2 THEN 2 ELSE 0 END)",
    "sum(decode(x,NULL,1,2,2,0))",
)
hashed("B09", "NVL with character precedence", "coalesce(s,'42')", "nvl(s,42)")
pair("B10", "DUAL with a constant", "SELECT sum(v),max('X') FROM f", "SELECT sum(v),max(dummy) FROM f CROSS JOIN dual")
pair(
    "B11",
    "SYSDATE, CURRENT_DATE, SYSTIMESTAMP",
    "SELECT sum(v),max(current_timestamp=current_timestamp),max(current_date=current_timestamp::DATE) FROM f",
    "SELECT sum(v),max(trunc(sysdate)=trunc(systimestamp)),max(trunc(current_date)=trunc(sysdate)) FROM f",
)
agg("C01", "Arithmetic with numeric strings", "sum(v+1.25),sum(v*2)", "sum(v+'1.25'),sum(v*'2')")
pair(
    "C02",
    "Comparisons, IN and BETWEEN",
    "SELECT sum(id) FROM f WHERE v>=2 AND v BETWEEN 1.5 AND 90 AND v IN (3,5,8)",
    "SELECT sum(id) FROM f WHERE v>='2' AND v BETWEEN '1.5' AND '90' AND v IN ('3','5','8')",
)
hashed("C03", "Concatenation with one NULL", "concat(s,c)", "s||c")
hashed("C04", "Concatenation with a number", "c||v", "c||v")
hashed("C05", "CONCAT with two nullable operands", "nullif(concat(s,x),'')", "concat(s,x)")
hashed("C06", "TRIM with empty results mapped to NULL", "nullif(trim(s),'')", "trim(s)")
hashed("C07", "LTRIM, RTRIM", "nullif(ltrim(s),''),nullif(rtrim(s),'')", "ltrim(s),rtrim(s)")
hashed("C08", "SUBSTR with zero length", "nullif(substr(s,2,2),'')", "substr(s,2,2)")
hashed("C09", "REPLACE substitution", "replace(s,'x','y')")
hashed("C10", "REPLACE deletion", "nullif(replace(s,'x',''),'')", "replace(s,'x','')")
agg(
    "C11",
    "Empty literals, spaces and NULLs",
    "count(if(v=1,NULL,c)),count(if(v=2,' ',NULL))",
    "count(if(v=1,'',c)),count(if(v=2,' ',''))",
)
for k, op in enumerate(["UNION ALL", "UNION", "INTERSECT", "EXCEPT", "EXCEPT ALL"]):
    # One half on each side. Include NULL, duplicates and numeric widening.
    def sets(operator, typ):
        return f"SELECT count(*),sum(z) FROM (SELECT x z FROM f WHERE id<=15000000 {operator} SELECT v::{typ} z FROM f WHERE id>15000000)"

    alias = op.replace("EXCEPT", "MINUS")
    pair(f"S{k+1:02}", alias, sets(op, "DECIMAL(9)"), sets(alias, "NUMBER(9)"))
pair(
    "S06",
    "UNION ALL with empty text",
    "SELECT count(*),sum(z) FROM (SELECT v z FROM f UNION ALL SELECT NULL)",
    "SELECT count(*),sum(z) FROM (SELECT v z FROM f UNION ALL SELECT '')",
    "30M+1",
)
pair(
    "J01",
    "(+) outer join with a predicate",
    "SELECT count(*),sum(b.k),sum(a.v) FROM f a LEFT JOIN dim b ON a.g=b.k AND b.flag=1",
    "SELECT count(*),sum(b.k),sum(a.v) FROM f a,dim b WHERE a.g=b.k(+) AND b.flag(+)=1",
)
pair(
    "J02",
    "Reversed and chained (+) outer joins",
    "SELECT count(*),sum(b.k),sum(m.k) FROM f a LEFT JOIN dim b ON a.g=b.k LEFT JOIN dim m ON b.k=m.k AND m.flag=2",
    "SELECT count(*),sum(b.k),sum(m.k) FROM f a,dim b,dim m WHERE b.k(+)=a.g AND m.k(+)=b.k AND m.flag(+)=2",
)
pair(
    "J03",
    "ROWNUM projection",
    "SELECT count(*),sum(rn),max(rn) FROM (SELECT row_number() OVER() rn FROM f)",
    "SELECT count(*),sum(rn),max(rn) FROM (SELECT rownum rn FROM f)",
)
pair(
    "J04",
    "ROWNUM limit",
    "SELECT sum(id) FROM (SELECT id FROM f LIMIT 3000000)",
    "SELECT sum(id) FROM f WHERE rownum<=3000000",
    "30M→3M",
)
pair(
    "J05",
    "ROWNUM top 100 after sorting",
    "SELECT sum(id) FROM (SELECT id FROM f ORDER BY v,id LIMIT 100)",
    "SELECT sum(id) FROM (SELECT id FROM f ORDER BY v,id) WHERE rownum<=100",
    "30M→100",
)
pair(
    "J06",
    "DUAL CONNECT BY LEVEL",
    "SELECT sum(i::INTEGER),sum((i=30000000)::INTEGER) FROM generate_series(1,30000000) q(i)",
    "SELECT sum(level),sum(connect_by_isleaf) FROM dual CONNECT BY level<=30000000",
)
for k, source in enumerate(
    [
        f"read_parquet('{DATA_DIR}/text.parquet')",
        f"read_csv('{DATA_DIR}/text.csv', header=true,columns={{'id':'INTEGER','txt':'VARCHAR'}})",
        f"read_csv('{DATA_DIR}/text.csv', header=true,columns={{'id':'INTEGER','txt':'VARCHAR'}},allow_quoted_nulls=false)",
    ]
):
    pair(
        f"F{k+1:02}",
        ["Empty strings in Parquet", "CSV default NULL handling", "CSV preserving quoted empty fields"][k],
        f"SELECT sum(id),count(txt),countif(strlen(txt)=0),countif(txt=' ') FROM {source}",
    )
pair(
    "F04",
    "Explicit NULL normalization in Parquet",
    f"SELECT sum(id),count(CASE WHEN strlen(txt)=0 THEN NULL ELSE txt END) FROM read_parquet('{DATA_DIR}/text.parquet')",
)


def seconds(key, name, a, b=None):
    agg(key, name, f"sum(epoch({a})::BIGINT)", f"sum(epoch({b or a})::BIGINT)")


seconds("D01", "DATE plus an integer", "d+1")
agg("D02", "DATE − DATE", "sum(d-DATE '2000-01-01')")
seconds("D03", "Adding fractional days from text", "d+INTERVAL 12 HOUR", "d+'0.5'")
seconds("D04", "TIMESTAMP minus fractional days", "t-INTERVAL 6 HOUR", "t-0.25")
agg("D05", "DATE difference including time of day", "sum(date_diff('second',d,dt))", "sum(round((dt-d)*86400)::BIGINT)")
seconds("D06", "CAST AS DATE with second precision", "t::TIMESTAMP_S", "CAST(t AS DATE)")
seconds("D07", "ADD_MONTHS", "d+INTERVAL 1 MONTH", "add_months(d,1)")
seconds("D08", "ADD_MONTHS at month end", "last_day(d+INTERVAL 1 MONTH)", "add_months(last_day(d),1)")
seconds("D09", "LAST_DAY preserving time of day", "last_day(d)+(t-d::TIMESTAMP)", "last_day(dt)")
seconds("D10", "NEXT_DAY", "date_trunc('week',d)+INTERVAL 7 DAY", "next_day(d,'MONDAY')")
agg(
    "D11",
    "Fractional MONTHS_BETWEEN",
    "sum(date_diff('month',DATE '2000-01-01',d)*31+day(d)-1)",
    "sum(round(months_between(d,DATE '2000-01-01')*31)::BIGINT)",
)
seconds("D12", "TRUNC to month", "date_trunc('month',t)", "trunc(t,'MM')")
seconds("D13", "TRUNC to ISO week", "date_trunc('week',t)", "trunc(t,'IW')")
seconds("D14", "ROUND to day", "date_trunc('day',t+INTERVAL 12 HOUR)", "round(t,'DD')")
seconds(
    "D15", "ROUND to month", "date_trunc('month',d)+IF(day(d)>=16,INTERVAL 1 MONTH,INTERVAL 0 DAY)", "round(d,'MM')"
)
agg("D16", "Numeric TRUNC", "sum(trunc(n,1))")
agg(
    "D17",
    "ORACLE_DATE against date-only storage",
    "sum(d-DATE '2000-01-01')::BIGINT",
    "sum(midnight-DATE '2000-01-01')::BIGINT",
)
seconds("I01", "DATE + HOUR", "d+INTERVAL '1' HOUR")
seconds("I02", "TIMESTAMP + DAY", "t+INTERVAL '1' DAY")
seconds("I03", "TIMESTAMP + MONTH", "t+INTERVAL '1' MONTH")
seconds("I04", "YEAR TO MONTH literal", "d+INTERVAL 14 MONTH", "d+INTERVAL '1-02' YEAR TO MONTH")
seconds("I05", "DAY TO SECOND literal", "t+INTERVAL '1 day 02:03:04'", "t+INTERVAL '1 02:03:04' DAY TO SECOND")
seconds("I06", "NUMTODSINTERVAL", "to_seconds(v)", "numtodsinterval(v,'SECOND')")
agg(
    "I07",
    "NUMTOYMINTERVAL",
    "sum(date_part('year',to_months(v))*12+date_part('month',to_months(v)))",
    "sum(date_part('year',numtoyminterval(v,'MONTH'))*12+date_part('month',numtoyminterval(v,'MONTH')))",
)
seconds("I08", "INTERVAL multiplication", "v*INTERVAL 1 SECOND")
seconds("I09", "INTERVAL addition and division", "(v*INTERVAL 2 SECOND+INTERVAL 2 SECOND)/2")
seconds("I10", "DAY TO SECOND difference", "t-d::TIMESTAMP", "(t-d::TIMESTAMP) DAY(9) TO SECOND(3)")
agg(
    "I11",
    "YEAR TO MONTH difference",
    "sum(date_diff('month',DATE '2000-01-01',d))",
    "sum(date_part('year',(d-DATE '2000-01-01') YEAR(9) TO MONTH)*12+date_part('month',(d-DATE '2000-01-01') YEAR(9) TO MONTH))",
)
seconds(
    "I12",
    "TO_DSINTERVAL with variable text",
    "CAST('1 day 02:03:'||lpad((v%60)::VARCHAR,2,'0') AS INTERVAL)",
    "to_dsinterval('1 02:03:'||lpad((v%60)::VARCHAR,2,'0'))",
)
seconds("I13", "TO_YMINTERVAL · ISO", "d+CAST((v%12)||' months' AS INTERVAL)", "d+to_yminterval('P'||(v%12)||'M')")
seconds("I14", "TIMESTAMP WITH TIME ZONE plus INTERVAL", "(t AT TIME ZONE 'UTC')+INTERVAL '1' DAY")
for i, (col, fmt, model) in enumerate(
    [
        ("ymd", "%Y%m%d", "YYYYMMDD"),
        ("iso", "%Y-%m-%d", "YYYY-MM-DD"),
        ("stamp", "%Y-%m-%d %H:%M:%S", "YYYY-MM-DD HH24:MI:SS"),
        ("yy", "%y%m%d", "RRMMDD"),
        ("iso", "%Y-%m-%d", "FXYYYY-MM-DD"),
    ],
    1,
):
    seconds(f"M{i:02}", "TO_DATE · " + model, f"strptime({col},'{fmt}')", f"to_date({col},'{model}')")
seconds("M06", "TO_TIMESTAMP", "strptime(stamp,'%Y-%m-%d %H:%M:%S')", "to_timestamp(stamp,'YYYY-MM-DD HH24:MI:SS')")
hashed("M07", "TO_CHAR · YYYYMMDD", "strftime(d,'%Y%m%d')", "to_char(d,'YYYYMMDD')")
hashed("M08", "TO_CHAR date and time", "strftime(t,'%Y-%m-%d %H:%M:%S')", "to_char(t,'YYYY-MM-DD HH24:MI:SS')")
hashed("M09", "TO_CHAR ISO week", "strftime(d,'%G-%V')", "to_char(d,'IYYY-IW')")
hashed("M10", "TO_CHAR · FMDay", "strftime(d,'%A')", "to_char(d,'FMDay')")
hashed(
    "M11",
    "TO_CHAR Korean weekday",
    "['일요일','월요일','화요일','수요일','목요일','금요일','토요일'][dayofweek(d)+1]",
    "to_char(d,'DAY','NLS_DATE_LANGUAGE=KOREAN')",
)
hashed("M12", "TO_CHAR thousands separators", "printf('%,.2f',id+0.25)", "to_char(id+0.25,'FM99,999,990.00')")
hashed(
    "M13",
    "TO_CHAR with NLS numeric characters",
    "replace(printf('%.2f',n),'.',',')",
    "to_char(n,'FM90D00','NLS_NUMERIC_CHARACTERS='',.''')",
)
hashed(
    "M14",
    "TO_CHAR FF3 and fixed text",
    "strftime(t,'%Y-%m-%dT%H:%M:%S.%g')",
    "to_char(t,'YYYY-MM-DD\"T\"HH24:MI:SS.FF3')",
)


def window(key, name, a, b, over="PARTITION BY g ORDER BY id ROWS UNBOUNDED PRECEDING"):
    def make(expr):
        term = expr if " OVER(" in expr else f"{expr} OVER({over})"
        return f"SELECT sum(hash(id,z)) FROM (SELECT id,{term} AS z FROM f)"

    pair(key, name, make(a), make(b))


pair(
    "A01",
    "RATIO_TO_REPORT",
    "SELECT sum(round(z*10000000)) FROM (SELECT v/nullif(sum(v) OVER(PARTITION BY g),0) z FROM f)",
    "SELECT sum(round(z*10000000)) FROM (SELECT ratio_to_report(v) OVER(PARTITION BY g) z FROM f)",
)
for k, fn in enumerate(["max", "min"]):
    order = ["desc", "asc"][k]
    pair(
        f"A{k+2:02}",
        f"{fn.upper()} KEEP with ties",
        f"SELECT sum(hash(g,z)) FROM (SELECT g,arg_min_null(x,create_sort_key(p,'desc nulls first',x,'{order} nulls last')) z FROM f GROUP BY g)",
        f"SELECT sum(hash(g,z)) FROM (SELECT g,{fn}(x) KEEP (DENSE_RANK LAST ORDER BY p) z FROM f GROUP BY g)",
    )
pair(
    "A04",
    "SUM KEEP with ties",
    "SELECT sum(hash(g,z)) FROM (SELECT g,sum(x) z FROM (SELECT g,x FROM f QUALIFY dense_rank() OVER(PARTITION BY g ORDER BY p DESC)=1) GROUP BY g)",
    "SELECT sum(hash(g,z)) FROM (SELECT g,sum(x) KEEP(DENSE_RANK LAST ORDER BY p) z FROM f GROUP BY g)",
)
pair(
    "A05",
    "COUNT, AVG, STDDEV, VARIANCE KEEP",
    "SELECT sum(hash(g,a,b,c,d,e)) FROM (SELECT g,count(*) a,count(x) b,round(avg(x),5) c,round(stddev_samp(x),5) d,round(var_samp(x),5) e FROM (SELECT g,x FROM f QUALIFY dense_rank() OVER(PARTITION BY g ORDER BY p)=1) GROUP BY g)",
    "SELECT sum(hash(g,a,b,c,d,e)) FROM (SELECT g,count(*) KEEP(DENSE_RANK FIRST ORDER BY p) a,count(x) KEEP(DENSE_RANK FIRST ORDER BY p) b,round(avg(x) KEEP(DENSE_RANK FIRST ORDER BY p),5) c,round(stddev(x) KEEP(DENSE_RANK FIRST ORDER BY p),5) d,round(variance(x) KEEP(DENSE_RANK FIRST ORDER BY p),5) e FROM f GROUP BY g)",
)
pair(
    "A06",
    "KEEP OVER partition total",
    "SELECT sum(z) FROM (SELECT sum(IF(p=mx,x,NULL)) OVER(PARTITION BY g) z FROM (SELECT g,p,x,max(p) OVER(PARTITION BY g) mx FROM f))",
    "SELECT sum(z) FROM (SELECT sum(x) KEEP(DENSE_RANK LAST ORDER BY p) OVER(PARTITION BY g) z FROM f)",
)
pair(
    "A07",
    "Ordered LISTAGG",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(c,',' ORDER BY id) z FROM f GROUP BY g)",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(c,',') WITHIN GROUP (ORDER BY id) z FROM f GROUP BY g)",
)
pair(
    "A08",
    "LISTAGG DISTINCT",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(DISTINCT c,',' ORDER BY c) z FROM f GROUP BY g)",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(DISTINCT c,',') WITHIN GROUP (ORDER BY c) z FROM f GROUP BY g)",
)
pair(
    "A09",
    "LISTAGG OVER without a delimiter",
    "SELECT sum(hash(id,z)) FROM (SELECT id,listagg(c,'' ORDER BY id) OVER(PARTITION BY id//32) z FROM f)",
    "SELECT sum(hash(id,z)) FROM (SELECT id,listagg(c) WITHIN GROUP (ORDER BY id) OVER(PARTITION BY id//32) z FROM f)",
)
pair(
    "A10",
    "LISTAGG with an empty delimiter",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(c,'' ORDER BY id) z FROM f GROUP BY g)",
    "SELECT sum(hash(g,z)) FROM (SELECT g,listagg(c,'' ORDER BY id) z FROM f GROUP BY g)",
)
window(
    "A11",
    "PERCENTILE_CONT OVER",
    "quantile_cont(x,0.5)",
    "percentile_cont(0.5) WITHIN GROUP (ORDER BY x)",
    "PARTITION BY g",
)
window(
    "A12",
    "PERCENTILE_DISC OVER · DESC",
    "quantile_disc(x,-0.25)",
    "percentile_disc(0.25) WITHIN GROUP (ORDER BY x DESC)",
    "PARTITION BY g",
)
for k, fn in enumerate(["lag", "lead", "first_value", "last_value", "nth_value"]):
    args = "x,2" if fn == "nth_value" else "x"
    window(f"W{k+1:02}", fn.upper() + " IGNORE NULLS", f"{fn}({args} IGNORE NULLS)", f"{fn}({args}) IGNORE NULLS")
window("W06", "NTH_VALUE FROM FIRST · RESPECT NULLS", "nth_value(x,2)", "nth_value(x,2) FROM FIRST RESPECT NULLS")
window("W07", "NTH_VALUE FROM LAST · 1", "last_value(x IGNORE NULLS)", "nth_value(x,1) FROM LAST IGNORE NULLS")
window(
    "W08",
    "NTH_VALUE FROM LAST · 2",
    "nth_value(x,2 IGNORE NULLS) OVER(PARTITION BY g ORDER BY id DESC ROWS BETWEEN CURRENT ROW AND UNBOUNDED FOLLOWING)",
    "nth_value(x,2) FROM LAST IGNORE NULLS",
)
agg("R01", "Hypothetical RANK", "1+count(*) FILTER(WHERE x<42)", "rank(42) WITHIN GROUP(ORDER BY x)")
agg(
    "R02",
    "Hypothetical DENSE_RANK",
    "1+count(DISTINCT x) FILTER(WHERE x<42)",
    "dense_rank(42) WITHIN GROUP(ORDER BY x)",
)
agg(
    "R03",
    "Hypothetical PERCENT_RANK",
    "count(*) FILTER(WHERE x<42)/count(*)",
    "percent_rank(42) WITHIN GROUP(ORDER BY x)",
)
agg(
    "R04",
    "Hypothetical CUME_DIST",
    "(1+count(*) FILTER(WHERE x<=42))/(1+count(*))",
    "cume_dist(42) WITHIN GROUP(ORDER BY x)",
)
agg(
    "R05",
    "Hypothetical DENSE_RANK with multiple keys",
    "1+count(DISTINCT row(p,x)) FILTER(WHERE p<42 OR (p=42 AND (x>30 OR x IS NULL)))",
    "dense_rank(42,30) WITHIN GROUP(ORDER BY p,x DESC NULLS FIRST)",
)
agg(
    "R06", "STDDEV, VARIANCE", "round(stddev_samp(x),5),round(var_samp(x),5)", "round(stddev(x),5),round(variance(x),5)"
)
agg(
    "R07",
    "WIDTH_BUCKET with integers",
    "sum(CASE WHEN v<0 THEN 0 WHEN v>=90 THEN 10 ELSE floor(v/10)+1 END)::BIGINT",
    "sum(width_bucket(v,0,90,9))",
)
agg(
    "R08",
    "WIDTH_BUCKET with descending decimals",
    "sum(CASE WHEN n>90 THEN 0 WHEN n<=0 THEN 10 ELSE floor((90-n)/10)+1 END)::BIGINT",
    "sum(width_bucket(n,90,0,9))",
)
agg(
    "R09",
    "WIDTH_BUCKET with dates",
    "sum(CASE WHEN d<DATE '2000-01-01' THEN 0 WHEN d>=DATE '2020-01-01' THEN 6 ELSE floor((d-DATE '2000-01-01')*5/7305)+1 END)::BIGINT",
    "sum(width_bucket(d,DATE '2000-01-01',DATE '2020-01-01',5))",
)

# Extra controls isolate representation, full calendar rules, interval materialization and native SQL.
agg(
    "D18",
    "MONTHS_BETWEEN with month-end rules",
    "sum(round((date_diff('month',DATE '2000-01-31',d)+CASE WHEN day(d)=31 OR d=last_day(d) THEN 0 ELSE (day(d)-31)/31.0 END)*31)::BIGINT)",
    "sum(round(months_between(d,DATE '2000-01-31')*31)::BIGINT)",
)
agg(
    "I15",
    "YEAR TO MONTH with INTERVAL construction on both sides",
    "sum(date_part('year',to_months(date_diff('month',DATE '2000-01-01',d)::INTEGER))*12+date_part('month',to_months(date_diff('month',DATE '2000-01-01',d)::INTEGER)))",
    CASES['I11'][2].removeprefix("SELECT ").removesuffix(" FROM f"),
)
hashed("I16", "NUMTOYMINTERVAL construction only", "to_months(v)", "numtoyminterval(v,'MONTH')")
pair(
    "N01",
    "ROLLUP, GROUPING_ID",
    "SELECT sum(hash(g,p,gid,z)) FROM (SELECT g,p,grouping_id(g,p) gid,sum(v) z FROM f GROUP BY ROLLUP(g,p))",
)
pair(
    "N02",
    "CUBE subtotals across dimensions",
    "SELECT sum(hash(g,p,gid,z)) FROM (SELECT g,p,grouping_id(g,p) gid,sum(v) z FROM f GROUP BY CUBE(g,p))",
)
pair("N03", "PIVOT", "SELECT sum(hash(g,a,b,c)) FROM (PIVOT f ON p IN (0 AS a,1 AS b,2 AS c) USING sum(v) GROUP BY g)")
pair("N04", "MEDIAN", "SELECT sum(hash(g,z)) FROM (SELECT g,median(v) z FROM f GROUP BY g)")
pair(
    "N05",
    "NTILE, ROW_NUMBER, RANK, DENSE_RANK",
    "SELECT sum(hash(id,z,r,rk,dr)) FROM (SELECT id,ntile(10) OVER w z,row_number() OVER w r,rank() OVER w rk,dense_rank() OVER w dr FROM f WINDOW w AS (PARTITION BY g ORDER BY v,id))",
)
hashed(
    "N06",
    "REGEXP_MATCHES, REGEXP_REPLACE, REGEXP_EXTRACT",
    "regexp_matches(s,'x$'),regexp_replace(s,'x','z'),regexp_extract(s,'[A-Z]')",
)
pair(
    "N07",
    "GROUPING SETS",
    "SELECT sum(hash(g,p,gid,z)) FROM (SELECT g,p,grouping_id(g,p) gid,sum(v) z FROM f GROUP BY GROUPING SETS((g),(p),()))",
)
pair("S07", "EXCEPT with matching types", "SELECT sum(v) FROM (SELECT v FROM f EXCEPT SELECT 42)")
pair(
    "J07",
    "(+) with an inline view",
    "SELECT sum(a.v),count(b.k) FROM f a LEFT JOIN (SELECT k FROM dim WHERE flag=2) b ON a.g=b.k",
    "SELECT sum(a.v),count(b.k) FROM f a,(SELECT k FROM dim WHERE flag=2) b WHERE a.g=b.k(+)",
)
pair(
    "C12",
    "Implicit numeric conversion in NVL2",
    "SELECT sum(coalesce(x,0)+CASE WHEN x IS NOT NULL THEN 1 ELSE 3 END) FROM f",
    "SELECT sum(nvl(x,'0')+nvl2(x,1,'3')) FROM f",
)
pair(
    "D19",
    "ORACLE_DATE with matching second precision",
    "SELECT sum((epoch(midnight)-epoch(TIMESTAMP '2000-01-01'))/86400)::BIGINT FROM f",
    "SELECT sum(midnight-DATE '2000-01-01')::BIGINT FROM f",
)
pair(
    "D20",
    "ORACLE_DATE filter at second precision",
    "SELECT sum(id) FROM f WHERE dt>=TIMESTAMP_S '2010-01-01'",
    "SELECT sum(id) FROM f WHERE dt>=CAST('2010-01-01' AS ORACLE_DATE)",
)
pair(
    "H01",
    "CONNECT BY PRIOR with cycle detection",
    """WITH RECURSIVE src AS MATERIALIZED (SELECT *,row_number() OVER () AS rid FROM org),
       walk(id,lvl,trail) AS (SELECT id,1,[rid] FROM src WHERE mgr IS NULL UNION ALL
       SELECT o.id,w.lvl+1,CASE WHEN list_contains(w.trail,o.rid) THEN error('cycle') ELSE list_append(w.trail,o.rid) END
       FROM walk w JOIN src o ON w.id=o.mgr)
       SELECT count(*),sum(lvl),max(lvl) FROM walk""",
    "SELECT count(*),sum(level),max(level) FROM org START WITH mgr IS NULL CONNECT BY PRIOR id=mgr",
)


# A block always starts and ends at a complete tree boundary. Link the last child back to its root.
org_block = """(SELECT id,coalesce(mgr,id+9) AS mgr,nm FROM org WHERE id BETWEEN @LO@ AND @HI@)"""
ref_tree = f"""
WITH RECURSIVE src AS MATERIALIZED (SELECT *,row_number() OVER(ORDER BY id DESC) rid FROM {org_block}),
tree(id,lvl,trail,par,rt,path_txt) AS (
 SELECT id,1,[rid],NULL::INTEGER,id,'/'||nm FROM src WHERE id%10=1
 UNION ALL
 SELECT o.id,w.lvl+1,list_append(w.trail,o.rid),w.id,w.rt,w.path_txt||'/'||o.nm
 FROM tree w JOIN src o ON w.id=o.mgr AND NOT list_contains(w.trail,o.rid))
SELECT id,lvl,par,rt,path_txt,
       (NOT EXISTS(SELECT 1 FROM src o WHERE o.mgr=w.id AND NOT list_contains(w.trail,o.rid)))::INTEGER lf,
       (EXISTS(SELECT 1 FROM src o WHERE o.mgr=w.id AND list_contains(w.trail,o.rid)))::INTEGER cy
FROM tree w ORDER BY trail
"""
oracle_tree = f"""
SELECT e.id,level AS lvl,PRIOR e.id AS par,CONNECT_BY_ROOT e.id AS rt,
       SYS_CONNECT_BY_PATH(e.nm,'/') AS path_txt,CONNECT_BY_ISLEAF AS lf,CONNECT_BY_ISCYCLE AS cy
FROM {org_block} e START WITH e.id%10=1 CONNECT BY NOCYCLE PRIOR e.id=e.mgr ORDER SIBLINGS BY e.id DESC
"""


def tree_checksum(sql):
    return f"""SELECT count(*),sum(lf),sum(cy),sum(hash(seq,id,lvl,par,rt,path_txt,lf,cy))
    FROM (SELECT row_number() OVER() seq,* FROM ({sql}) ordered_nodes)"""


pair(
    "H02",
    "NOCYCLE with root, parent, path, leaf and cycle flags and sibling order",
    tree_checksum(ref_tree),
    tree_checksum(oracle_tree),
    "1M×30",
)

# COPY and INSERT target temporary tables. Include writing and the verification scan.
for k, (ext, fmt) in enumerate([("csv", "CSV, HEADER"), ("parquet", "PARQUET")]):

    def load_and_check(t):
        return f"""CREATE OR REPLACE TEMP TABLE staging(id INTEGER,txt {t});
        COPY staging FROM '{DATA_DIR}/text.{ext}' (FORMAT {fmt});
        SELECT count(*),count(txt),countif(strlen(txt)=0),countif(txt=' ') FROM staging"""

    pair(f"F{k+5:02}", "COPY FROM " + ext.upper(), load_and_check("VARCHAR"), load_and_check("VARCHAR2(64)"))
pair(
    "F07",
    "INSERT with file input normalization",
    f"""CREATE OR REPLACE TEMP TABLE staging(id INTEGER,txt VARCHAR);
INSERT INTO staging SELECT id,CASE WHEN strlen(txt)=0 THEN NULL ELSE txt END FROM read_parquet('{DATA_DIR}/text.parquet');
SELECT count(*),count(txt),countif(strlen(txt)=0),countif(txt=' ') FROM staging""",
)


def block(query, i):
    return query.replace("@LO@", str(i * 1000000 + 1)).replace("@HI@", str((i + 1) * 1000000))


pair(
    "P01",
    "NVL with a bound empty string",
    "PREPARE stmt AS SELECT sum(hash(coalesce($1::VARCHAR,c))) FROM f;\nEXECUTE stmt(NULL)",
    "PREPARE stmt AS SELECT sum(hash(nvl($1::VARCHAR2(4),c))) FROM f;\nEXECUTE stmt('')",
)
pair(
    "P02",
    "ROWNUM with a bound limit",
    "PREPARE stmt AS SELECT sum(id) FROM (SELECT id FROM f LIMIT $1);\nEXECUTE stmt(3000000)",
    "PREPARE stmt AS SELECT sum(id) FROM f WHERE rownum<=$1;\nEXECUTE stmt(3000000)",
    "30M→3M",
)
pair(
    "P03",
    "CONNECT BY LEVEL with a bound limit",
    "PREPARE stmt AS SELECT sum(i::INTEGER) FROM generate_series(1,$1) u(i);\nEXECUTE stmt(30000000)",
    "PREPARE stmt AS SELECT sum(level) FROM dual CONNECT BY level<=$1;\nEXECUTE stmt(30000000)",
)
pair(
    "P04",
    "Recursive CTE with an empty string anchor",
    """WITH RECURSIVE r(j,s) AS (SELECT 1,NULL::VARCHAR FROM f WHERE id<=10000000
     UNION ALL SELECT j+1,concat(s,'x') FROM r WHERE j<3) SELECT count(*),count(s),sum(length(s)) FROM r""",
    """WITH RECURSIVE r(j,s) AS (SELECT 1,'' FROM f WHERE id<=10000000
     UNION ALL SELECT j+1,s||'x' FROM r WHERE j<3) SELECT count(*),count(s),sum(length(s)) FROM r""",
    "10M→30M",
)
pair(
    "P05",
    "NVL2 short-circuit evaluation",
    "SELECT sum(CASE WHEN v IS NOT NULL THEN id ELSE error('unused') END) FROM f",
    "SELECT sum(nvl2(v,id,error('unused'))) FROM f",
)
seconds("M15", "TO_DATE default conversion", "iso::TIMESTAMP_S", "to_date(iso)")
hashed("M16", "TO_CHAR default conversion", "v::VARCHAR", "to_char(v)")
agg("M17", "TRUNC with precision supplied as text", "sum(trunc(n,1))", "sum(trunc(n,'1'))")
seconds("D21", "Days plus DATE", "d+INTERVAL 6 HOUR", "0.25+d")
seconds("I17", "INTERVAL − INTERVAL", "v*INTERVAL 1 SECOND-INTERVAL 1 SECOND")
seconds(
    "I18",
    "Year-month and day-time intervals from text",
    "t+INTERVAL '1 year 2 months'+INTERVAL '1 day 02:03:04'",
    "t+to_yminterval('1-02')+to_dsinterval('1 02:03:04')",
)
pair(
    "R10",
    "WIDTH_BUCKET with numeric strings",
    "SELECT sum(CASE WHEN v<0 THEN 0 WHEN v>=90 THEN 10 ELSE floor(v/10)+1 END)::BIGINT FROM f",
    "SELECT sum(width_bucket(v,'0','90',9)) FROM f",
)
pair(
    "R11",
    "STDDEV and VARIANCE for small groups including singletons",
    "SELECT sum(hash(j,round(a,5),round(b,5))) FROM (SELECT id//10 j,coalesce(stddev_samp(v),0) a,coalesce(var_samp(v),0) b FROM f GROUP BY j)",
    "SELECT sum(hash(j,round(a,5),round(b,5))) FROM (SELECT id//10 j,stddev(v) a,variance(v) b FROM f GROUP BY j)",
)

# Diagnostic controls vary only the reference predicate, storage units or display language.
agg(
    "R12",
    "CUME_DIST with an expanded control expression",
    "(1+count(*) FILTER(WHERE x<42 OR x IS NOT DISTINCT FROM 42))/(1+count(*))",
    "cume_dist(42) WITHIN GROUP(ORDER BY x)",
)
agg(
    "R13",
    "WIDTH_BUCKET with dates expressed as day offsets",
    CASES['R09'][1].removeprefix("SELECT ").removesuffix(" FROM f"),
    "sum(width_bucket(d-DATE '2000-01-01',0,7305,5))",
)
hashed(
    "M18",
    "TO_CHAR against an English weekday lookup",
    "['Sunday','Monday','Tuesday','Wednesday','Thursday','Friday','Saturday'][dayofweek(d)+1]",
    "to_char(d,'FMDay')",
)


def profile(pattern):
    OUT.mkdir(exist_ok=True, parents=True)
    for key, (name, a, b, scope) in CASES.items():
        if not re.fullmatch(pattern, key):
            continue
        for i, (shell, query) in enumerate(zip((BASE, CURRENT), (a, b))):
            if ";" in query:
                raise ValueError("Profile only single statements")
            q = block(query, 0)
            path = OUT / f"profile-{key}-{i}.json"
            stats = cli(
                shell,
                f"""{q};
            SET enable_profiling='json';
            SET profiling_output='{path}';
            {q};""",
            )
            if stats.returncode or not path.exists():
                raise RuntimeError(stats.stderr)
            data = json.loads(path.read_text(encoding="utf8"))
            operators = []

            def visit(node):
                operators.append((round(node["timing"] * 1000, 2), node["name"]))
                for child in node.get("children", []):
                    visit(child)

            for node in data["operator"]:
                visit(node)
            print(
                key,
                i,
                "peak MiB",
                round(data["system"]["peak_buffer_memory"] / 2**20),
                "spill MiB",
                round(data["system"]["peak_temp_dir_size"] / 2**20),
                "CPU ms",
                sorted(operators, reverse=True)[:3],
                flush=True,
            )


def export_csv():
    with (OUT / "scale30m.csv").open("w", encoding="utf-8-sig", newline="") as fp:
        writer = csv.writer(fp)
        writer.writerow(
            [
                "case",
                "label",
                "rows",
                "mode",
                "trial",
                "order",
                "before_version",
                "after_version",
                "warmup_runs_per_side",
                "before_ms",
                "after_ms",
                "change_pct",
                "before_samples_ms",
                "after_samples_ms",
                "checked_output",
                "before_sql",
                "after_sql",
            ]
        )
        for key, (name, a, b, scope) in CASES.items():
            expected = None
            files = sorted(OUT.glob(f"*-{key}.json"))
            if not any(x.stem.startswith("run") for x in files):
                raise ValueError(f"Missing measurements for {key}")
            for p in files:
                data = json.loads(p.read_text(encoding="utf8"))
                if data.get("warmup_runs_per_side") != 1:
                    raise ValueError(f"Missing full warm-up for {p}")
                if data['sql'] != [a, b]:
                    raise ValueError(f"SQL changed since {p}")
                if expected is not None and expected != data['result']:
                    raise ValueError(f"Output changed between trials for {key}")
                expected = data['result']
                mode, trial = re.fullmatch(r"(run|same)(\d+)-.*", p.stem).groups()
                t0, t1 = map(statistics.median, data["ms"])
                writer.writerow(
                    [
                        key,
                        name,
                        scope,
                        mode,
                        trial,
                        "AB" if data["order"][0] == 0 else "BA",
                        *data["shell"],
                        data["warmup_runs_per_side"],
                        round(t0, 5),
                        round(t1, 5),
                        round(100 * (t1 / t0 - 1), 3),
                        *map(json.dumps, data["ms"]),
                        data["result"],
                        a,
                        b,
                    ]
                )
    print(OUT / "scale30m.csv")


def measure(shell, query, reps):
    # Run one complete workload in this connection before enabling the CLI timer.
    # PREPARE is setup. COPY/INSERT include staging and verification in every run.
    setup = ""
    sample = query.rstrip() + ";\n"
    batch_count = 1
    if "@LO@" in query:
        batch_count = N // 1_000_000
        sample = "".join(block(query, i) + ";\n" for i in range(batch_count))
    elif sample.startswith("PREPARE "):
        prepare, sample = sample.split(";\n", 1)
        setup = prepare + ";\n"
    statements = 3 if "TEMP TABLE staging" in query else batch_count
    run = cli(shell, setup + sample + ".timer on 9\n" + sample * reps)
    if run.returncode:
        raise RuntimeError((run.stderr or run.stdout)[-1200:])
    times = []
    rows = []
    for line in run.stdout.splitlines():
        m = re.match(r"Run Time \(s\): real ([0-9.]+)", line)
        if m:
            times.append(round(float(m[1]) * 1000, 6))
        elif line.strip():
            rows.append(line.strip())
    if len(times) != reps * statements or len(rows) != (reps + 1) * batch_count:
        raise RuntimeError(f"Unexpected output: {len(rows)} rows, {len(times)} timers, stderr={run.stderr[:200]}")
    measured = rows[batch_count:]
    first = measured[:batch_count]
    if measured != first * reps:
        raise RuntimeError(f"Unstable measured results: {measured[:5]}")
    if batch_count > 1 and not all(x.startswith("1000000,700000,100000,") for x in first):
        raise RuntimeError(f"Invalid batch results: {first[:2]}")
    samples = [round(sum(times[i : i + statements]), 6) for i in range(0, len(times), statements)]
    return (first if batch_count > 1 else first[0]), samples


def version(shell):
    return subprocess.check_output([str(shell), "-no-agent", "-no-init", "-version"], encoding="utf8").strip()


def small_query(key, sql, rows, directory):
    # Scale only cardinality bounds. A01 also contains 10000000, but as a rounding factor.
    if key in {"S01", "S02", "S03", "S04", "S05"}:
        return sql.replace(str(N // 2), str(rows // 2))
    if key in {"J04", "P02"}:
        return sql.replace(str(N // 10), str(rows // 10))
    if key in {"J06", "P03"}:
        return sql.replace(str(N), str(rows))
    if key == "P04":
        return sql.replace(str(N // 3), str(rows // 3))
    if key == "H02":
        return sql.replace("@LO@", "1").replace("@HI@", str(rows))
    if key == "A05":
        # At this scale the first rank can have exactly one non-NULL value. Oracle returns
        # zero in that case and NULL for an empty sample. Leave the historical 30M SQL unchanged.
        for fn in ("stddev_samp", "var_samp"):
            sql = sql.replace(f"{fn}(x)", f"CASE WHEN count(x)=1 THEN 0.0 ELSE {fn}(x) END")
    return sql.replace(f"'{DATA_DIR}/text.", f"'{directory}/text.")


def check_values(cases, rows):
    # Build the reference fixture once, preserving true empty strings in the source files.
    with TemporaryDirectory(prefix="oracle-value-check-") as tmp:
        db = Path(tmp) / "check.duckdb"
        directory = Path(tmp).as_posix().replace("'", "''")
        created = cli(BASE, fixture(rows, directory), create=True, db=db)
        if created.returncode:
            raise RuntimeError(created.stderr)
        for key, (label, before, after, _) in cases.items():
            outputs = []
            for shell, sql in ((BASE, before), (CURRENT, after)):
                query = small_query(key, sql, rows, directory)
                result = cli(shell, query + ";", db=db)
                if result.returncode:
                    raise RuntimeError(f"{key} {shell}: {result.stderr}")
                outputs.append(result.stdout.splitlines())
            if len(outputs[0]) != 1 or outputs[0] != outputs[1]:
                raise RuntimeError(f"{key}: unexpected result rows: {outputs}")
            if key == "H02" and outputs[0][0].split(",")[:3] != [str(rows), str(7 * rows // 10), str(rows // 10)]:
                raise RuntimeError(f"{key}: incorrect tree, leaf or cycle counts: {outputs[0]}")
            print(key, label, outputs[0][0], flush=True)
        print(f"Checked {len(cases)} SQL pairs with {rows} fact rows")


def run_cases(pattern, trial, reps, same, validate=None):
    OUT.mkdir(exist_ok=True, parents=True)
    sides = [CURRENT if same else BASE, CURRENT]
    versions = list(map(version, sides))
    print(versions, flush=True)
    failures = []
    for key, (name, a, b, scope) in CASES.items():
        if not re.fullmatch(pattern, key):
            continue
        name_out = OUT / f"{'same' if same else 'run'}{trial}-{key}.json"
        pair_sql = [a, b]
        if name_out.exists():
            old = json.loads(name_out.read_text(encoding="utf8"))
            if (
                old["sql"] == pair_sql
                and old["shell"] == versions
                and old.get("warmup_runs_per_side") == 1
                and all(len(samples) == reps for samples in old["ms"])
            ):
                continue
        order = [0, 1] if (int(key[1:]) + trial) % 2 == 0 else [1, 0]
        print(key, "AB" if order[0] == 0 else "BA", end=" ", flush=True)
        try:
            results = [None, None]
            timings = [None, None]
            for side in order:
                results[side], timings[side] = measure(sides[side], pair_sql[side], reps)
            if results[0] != results[1]:
                raise RuntimeError(f"Different outputs: {results}")
            if validate:
                validate(key, results[0], N)
            stats = [statistics.median(v) for v in timings]
            rec = dict(
                case=key,
                label=name,
                scope=scope,
                shell=versions,
                sql=pair_sql,
                order=order,
                warmup_runs_per_side=1,
                result=results[0],
                ms=timings,
            )
            name_out.write_text(json.dumps(rec, ensure_ascii=False, indent=2), encoding="utf8")
            print(f"{stats[0]:.3f} {stats[1]:.3f} {(stats[1]/stats[0]-1)*100:+.1f}%", flush=True)
        except (RuntimeError, subprocess.TimeoutExpired) as exc:
            print("FAILED", str(exc)[:560], flush=True)
            failures.append(key)
    if failures:
        raise SystemExit("Failed cases " + ", ".join(failures))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--joins", action="store_true", help="Use the separate J08-J30 join suite and its own database")
    parser.add_argument(
        "--check", action="store_true", help="Compare results on temporary small fixtures without timing"
    )
    parser.add_argument("--create", action="store_true")
    parser.add_argument("--cases", default=".*", help="Full-match regex of case IDs")
    parser.add_argument("--trial", default=1, type=int)
    parser.add_argument("--reps", default=3, type=int, help="Measured runs per side after one discarded full run")
    parser.add_argument("--same", action="store_true", help="Use the candidate shell for both sides")
    parser.add_argument("--profile", action="store_true", help="Record an additional JSON profile, not a timed sample")
    parser.add_argument("--export", action="store_true", help="Write checked pairs and raw samples as CSV")
    args = parser.parse_args()
    if args.check and (args.create or args.export or args.profile or args.same):
        parser.error("Use --check on its own or with --joins and/or --cases")
    if args.joins or args.check:
        import scale30m_joins as joins

        if args.joins:
            DB = DATA_DIR / "joins" / "joins.duckdb"
            OUT = DB.parent / "warm1"
            CASES.clear()
        fact_keys = set(CASES)
        joins.register(pair)
    if args.reps < 1 or args.trial < 1:
        parser.error("Use positive integer repetitions and trial numbers")
    if not any(re.fullmatch(args.cases, key) for key in CASES):
        parser.error("No matching case IDs")
    if args.check:
        selected = {k: v for k, v in CASES.items() if re.fullmatch(args.cases, k)}
        facts = {k: v for k, v in selected.items() if k in fact_keys}
        join_cases = {k: v for k, v in selected.items() if k not in fact_keys}
        if facts:
            check_values(facts, joins.CHECK_ROWS)
        if join_cases:
            joins.check(cli, BASE, CURRENT, join_cases)
        print(f"Passed {len(selected)} value checks without timing")
    elif args.create and args.joins:
        create_database(joins.fixture(N))
        joins.validate_fixture(cli, BASE, N)
    elif args.create:
        create_data()
    elif args.profile:
        profile(args.cases)
    elif args.export:
        export_csv()
    else:
        run_cases(args.cases, args.trial, args.reps, args.same, joins.validate_result if args.joins else None)
