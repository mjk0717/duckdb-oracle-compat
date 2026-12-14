"""Compare Oracle reporting idioms with expressions returning the same results on an earlier shell."""

from conversions import main

SETUP = """
SET threads=1;
SET enable_progress_bar=false;
CREATE TABLE sales AS
SELECT i::INTEGER AS id, (i%1000)::INTEGER AS dept,
       ((i//1000)%80)::INTEGER AS period_no,
       (i%97)::INTEGER AS amount,
       IF(i%7=0,NULL,(i%97)::INTEGER) AS observed,
       chr((65+i%26)::INTEGER) AS code
FROM range(1000000) t(i);
"""

CASES = [
    ("group control", "SELECT sum(n) FROM (SELECT dept,sum(amount) n FROM sales GROUP BY dept)"),
    (
        "report share",
        "SELECT sum(round(share*1000000)) FROM (SELECT amount/nullif(sum(amount) OVER(PARTITION BY dept),0) share FROM sales)",
        "SELECT sum(round(share*1000000)) FROM (SELECT ratio_to_report(amount) OVER(PARTITION BY dept) share FROM sales)",
    ),
    (
        "ordered list",
        "SELECT sum(hash(s)) FROM (SELECT dept,listagg(code,',' ORDER BY id) s FROM sales GROUP BY dept)",
        "SELECT sum(hash(s)) FROM (SELECT dept,listagg(code,',') WITHIN GROUP(ORDER BY id) s FROM sales GROUP BY dept)",
    ),
    (
        "KEEP max",
        "SELECT sum(n) FROM (SELECT dept,arg_min_null(amount,create_sort_key(period_no,'desc nulls first',amount,'desc nulls last')) n FROM sales GROUP BY dept)",
        "SELECT sum(n) FROM (SELECT dept,max(amount) KEEP(DENSE_RANK LAST ORDER BY period_no) n FROM sales GROUP BY dept)",
    ),
    (
        "KEEP sum",
        "SELECT sum(amount) FROM (SELECT amount FROM sales QUALIFY dense_rank() OVER(PARTITION BY dept ORDER BY period_no DESC)=1)",
        "SELECT sum(n) FROM (SELECT dept,sum(amount) KEEP(DENSE_RANK LAST ORDER BY period_no) n FROM sales GROUP BY dept)",
    ),
    (
        "running fill",
        "SELECT sum(n) FROM (SELECT last_value(observed IGNORE NULLS) OVER(PARTITION BY dept ORDER BY id) n FROM sales)",
        "SELECT sum(n) FROM (SELECT last_value(observed) IGNORE NULLS OVER(PARTITION BY dept ORDER BY id) n FROM sales)",
    ),
    (
        "percentile",
        "SELECT sum(n) FROM (SELECT quantile_cont(amount,0.5) OVER(PARTITION BY dept) n FROM sales)",
        "SELECT sum(n) FROM (SELECT percentile_cont(0.5) WITHIN GROUP(ORDER BY amount) OVER(PARTITION BY dept) n FROM sales)",
    ),
    (
        "hypothetical rank",
        "SELECT 1+count(*) FILTER(WHERE amount<42) FROM sales",
        "SELECT rank(42) WITHIN GROUP(ORDER BY amount) FROM sales",
    ),
    (
        "standard deviation",
        "SELECT round(stddev_samp(amount),6) FROM sales",
        "SELECT round(stddev(amount),6) FROM sales",
    ),
    (
        "numeric bucket",
        "SELECT sum(CASE WHEN amount<0 THEN 0 WHEN amount>=90 THEN 10 ELSE floor(amount/10)+1 END)::BIGINT FROM sales",
        "SELECT sum(width_bucket(amount,0,90,9)) FROM sales",
    ),
]

if __name__ == "__main__":
    main(SETUP, CASES)
