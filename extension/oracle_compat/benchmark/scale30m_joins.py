"""SQL pairs for the separate join workload of scale30m.py."""

from functools import partial
from pathlib import Path
from tempfile import TemporaryDirectory

TABLES = 7
CODE_ROWS = 900
CHECK_ROWS = 30_000


def fixture(rows):
    # Each next_id is a permutation. Chaining seven tables keeps one row per root,
    # without reducing every equality to the same join key.
    tables = [
        f"""CREATE TABLE j{k} AS
        SELECT i::INTEGER id, ((i-1+{k * 137})%{rows}+1)::INTEGER next_id,
               (hash(i,{k})%10000)::INTEGER amount, (hash(i,{k + 10})%10)::INTEGER flag,
               IF(i%17=0,NULL,(hash(i,{k + 20})%1000)::INTEGER) code"""
        + (
            """, IF(i%23=0,NULL,(hash(i,31)%1000)::INTEGER) alt_code,
               IF(pos=0,NULL,i-pos+(pos-1)//3)::INTEGER mgr"""
            if k == 1
            else ""
        )
        + f" FROM (SELECT i,(i-1)%10 pos FROM range(1,{rows + 1}) t(i));"
        for k in range(1, TABLES + 1)
    ]
    tables.append(f"""CREATE TABLE codes AS SELECT i::INTEGER k, (i%12)::INTEGER grp,
        'C'||lpad(i::VARCHAR,3,'0') AS title FROM range({CODE_ROWS}) t(i);
        CHECKPOINT;""")
    return "\n".join(tables)


def validate_fixture(cli, shell, rows):
    queries = [
        f"SELECT count(*),min(id),max(id),sum(id),sum(next_id),count(code) FROM j{k}" for k in range(1, TABLES + 1)
    ]
    check = cli(shell, ";\n".join(queries + ["SELECT count(*),count(DISTINCT k) FROM codes;"]))
    total = rows * (rows + 1) // 2
    expected = [f"{rows},1,{rows},{total},{total},{rows - rows // 17}"] * TABLES + [f"{CODE_ROWS},{CODE_ROWS}"]
    if check.returncode or check.stdout.splitlines() != expected:
        raise RuntimeError(f"Unexpected join fixture: {check.stdout} {check.stderr}")


def validate_result(key, output, rows):
    # A matching checksum alone would not catch two accidentally empty queries.
    try:
        values = [int(x) for x in output.split(",")]
    except ValueError as exc:
        raise RuntimeError(f"{key}: expected a single numeric summary, got {output!r}") from exc
    if len(values) < 3 or min(values) <= 0:
        raise RuntimeError(f"{key}: empty summary or missing matches: {output}")
    if "J08" <= key <= "J13":
        valid = values[:2] == [rows, rows * (rows + 1) // 2]
    elif key == "J17":
        valid = max(values[1:-1]) < values[0] < rows
    elif key == "J18":
        valid = values[:2] == [120, rows * 12]
    elif key == "J19":
        valid = values[:2] == [9, rows * 3]
    elif key in ("J14", "J15", "J16", "J23", "J24"):
        valid = values[0] == rows and all(x < rows for x in values[1:-1])
        if key in ("J15", "J16"):
            valid = valid and all(a > b for a, b in zip(values, values[1:-1]))
    elif key == "J27":
        valid = values[1] < values[0] < rows
    elif key == "J28":
        valid = values[0] == rows - rows // 17 and values[1] + values[2] < values[0]
    elif key == "J29":
        # Every original row survives. Overlaps duplicate matches, gaps and NULLs remain unmatched.
        valid = values[0] > rows and values[0] - values[1] == rows // 17 and values[1] > values[2]
    elif key == "J30":
        valid = values[:3] == [2 * rows - 1, rows, rows - 1]
    else:
        valid = values[0] < rows
    if not valid:
        raise RuntimeError(f"{key}: unexpected cardinality for {rows} rows: {output}")


def check(cli, base, current, cases):
    with TemporaryDirectory(prefix="oracle-join-check-") as tmp:
        run = partial(cli, db=Path(tmp) / "check.duckdb")
        created = run(base, fixture(CHECK_ROWS), create=True)
        if created.returncode:
            raise RuntimeError(created.stderr)
        validate_fixture(run, base, CHECK_ROWS)
        for key, (label, before, after, _) in cases.items():
            outputs = []
            for shell, sql in ((base, before), (current, after)):
                result = run(shell, sql + ";")
                if result.returncode:
                    raise RuntimeError(f"{key} {shell}: {result.stderr}")
                outputs.append(result.stdout.strip())
            if outputs[0] != outputs[1]:
                raise RuntimeError(f"{key}: different outputs: {outputs}")
            validate_result(key, outputs[0], CHECK_ROWS)
            print(key, label, outputs[0], flush=True)
        print(f"Checked {len(cases)} SQL pairs with {CHECK_ROWS} rows per table")


def register(pair):
    # Read a payload from every table and checksum its association with the root ID.
    # The two syntaxes express the same chain of equijoins.
    for n in range(2, TABLES + 1):
        columns = ",".join(f"t{i}.amount" for i in range(1, n + 1))
        select = f"SELECT count(*),sum(t1.id),sum(hash(t1.id,{columns})) FROM j1 t1"
        on = [f"t{i-1}.next_id=t{i}.id" for i in range(2, n + 1)]
        pair(
            f"J{n + 6:02}",
            f"Inner join of {n} tables",
            select + "".join(f" JOIN j{i} t{i} ON {expr}" for i, expr in enumerate(on, 2)),
            select + "".join(f", j{i} t{i}" for i in range(2, n + 1)) + " WHERE " + " AND ".join(on),
            f"30M×{n}",
        )

    star = """SELECT count(*),count(b.id),count(c.id),count(d.id),
        sum(hash(a.id,b.amount,c.amount,d.amount)) FROM j1 a"""
    pair(
        "J14",
        "Three independent (+) outer joins",
        star + """ LEFT JOIN j2 b ON a.id=b.id AND b.flag<8
        LEFT JOIN j3 c ON a.next_id=c.id AND c.flag<5
        LEFT JOIN j4 d ON a.id=d.id AND d.flag=1""",
        star + """, j2 b, j3 c, j4 d WHERE a.id=b.id(+) AND b.flag(+)<8
        AND a.next_id=c.id(+) AND c.flag(+)<5 AND a.id=d.id(+) AND d.flag(+)=1""",
        "30M×4",
    )
    chain = """SELECT count(*),count(b.id),count(c.id),count(d.id),count(e.id),count(f.id),count(g.id),
        sum(hash(a.id,b.amount,c.amount,d.amount,e.amount,f.amount,g.amount)) FROM j1 a"""
    pair(
        "J15",
        "Seven tables with chained (+) outer joins",
        chain + """ LEFT JOIN j2 b ON a.next_id=b.id AND b.flag<9
        LEFT JOIN j3 c ON b.next_id=c.id AND c.flag<9
        LEFT JOIN j4 d ON c.next_id=d.id AND d.flag<9
        LEFT JOIN j5 e ON d.next_id=e.id AND e.flag<9
        LEFT JOIN j6 f ON e.next_id=f.id AND f.flag<9
        LEFT JOIN j7 g ON f.next_id=g.id AND g.flag<9""",
        chain + """, j2 b,j3 c,j4 d,j5 e,j6 f,j7 g
        WHERE a.next_id=b.id(+) AND b.flag(+)<9 AND b.next_id=c.id(+) AND c.flag(+)<9
        AND c.next_id=d.id(+) AND d.flag(+)<9 AND d.next_id=e.id(+) AND e.flag(+)<9
        AND e.next_id=f.id(+) AND f.flag(+)<9 AND f.next_id=g.id(+) AND g.flag(+)<9""",
        "30M×7",
    )
    dependent = "SELECT count(*),count(b.id),count(c.id),sum(hash(a.id,b.amount,c.amount)) FROM j1 a"
    pair(
        "J16",
        "(+) predicate referencing two preceding tables",
        dependent + """ LEFT JOIN j2 b ON a.next_id=b.id AND b.flag<8
        LEFT JOIN j3 c ON a.id=c.id AND b.flag=c.flag""",
        dependent + """, j3 c,j2 b WHERE a.next_id=b.id(+) AND b.flag(+)<8
        AND a.id=c.id(+) AND b.flag=c.flag(+)""",
        "30M×3",
    )
    pair(
        "J17",
        "FULL OUTER JOIN with unmatched rows on both sides",
        """SELECT count(*),count(a.id),count(b.id),count(c.id),sum(hash(a.id,b.id,c.id))
        FROM (SELECT id FROM j1 WHERE flag<7) a
        FULL OUTER JOIN (SELECT id FROM j2 WHERE flag<6) b ON a.id=b.id
        FULL OUTER JOIN (SELECT id FROM j3 WHERE flag<5) c ON coalesce(a.id,b.id)=c.id""",
        scope="30M×3",
    )

    def grouped(sql):
        return f"SELECT count(*),sum(n),sum(hash(grp,lvl,n,amt)) FROM ({sql}) q"

    def by_month(levels):
        return grouped(f"""SELECT a.flag grp,m.lvl,count(*) n,sum(a.amount*m.lvl) amt
            FROM j1 a CROSS JOIN ({levels}) m GROUP BY a.flag,m.lvl""")

    pair(
        "J18",
        "CONNECT BY LEVEL with a 12-month cross join and grouping",
        by_month("SELECT i::INTEGER lvl FROM range(1,13) t(i)"),
        by_month("SELECT level lvl FROM dual CONNECT BY level<=12"),
        "30M×12 rows",
    )

    def by_depth(tree):
        return grouped(f"""SELECT c.k grp,t.lvl,count(*) n,sum(t.id) amt
            FROM ({tree}) t CROSS JOIN (SELECT k FROM codes WHERE k<3) c GROUP BY c.k,t.lvl""")

    pair(
        "J19",
        "CONNECT BY PRIOR with a code cross join and grouping",
        by_depth("""WITH RECURSIVE tree(id,lvl,trail) AS (
            SELECT id,1,[id] FROM j1 WHERE mgr IS NULL UNION ALL
            SELECT a.id,t.lvl+1,CASE WHEN list_contains(t.trail,a.id) THEN error('cycle')
                ELSE list_append(t.trail,a.id) END FROM tree t JOIN j1 a ON a.mgr=t.id)
            SELECT id,lvl FROM tree"""),
        by_depth("SELECT id,level lvl FROM (SELECT id,mgr FROM j1) s START WITH mgr IS NULL CONNECT BY PRIOR id=mgr"),
        "30M×3 rows",
    )

    facts = "SELECT count(*),sum(a.amount),sum(hash(a.id,a.code)) FROM j1 a"
    pair(
        "J20",
        "Nested IN subqueries",
        facts + """ SEMI JOIN (SELECT b.id FROM j2 b SEMI JOIN j3 c ON b.next_id=c.id AND c.flag<6
        WHERE b.flag<7) s ON a.next_id=s.id""",
        facts + """ WHERE a.next_id IN (SELECT b.id FROM j2 b WHERE b.flag<7
        AND b.next_id IN (SELECT c.id FROM j3 c WHERE c.flag<6))""",
        "30M×3",
    )
    pair(
        "J21",
        "Correlated subquery above the per-code average",
        facts + """ JOIN (SELECT code,avg(amount) mean_amt FROM j2 GROUP BY code) b
        ON a.code=b.code WHERE a.amount>b.mean_amt""",
        facts + " WHERE a.amount>(SELECT avg(b.amount) FROM j2 b WHERE b.code=a.code)",
        "30M×2",
    )
    inline = """SELECT count(*),sum(a.amount),sum(hash(a.id,b.total)) FROM j1 a
        JOIN (SELECT code,sum(amount) total FROM j2 WHERE flag<5 GROUP BY code HAVING count(*)>=2) b
        ON a.code=b.code"""
    pair("J22", "Inline view with GROUP BY and HAVING", inline, scope="30M×2")

    lookup = """SELECT count(*),count(title),sum(hash(id,title)) FROM (
        SELECT a.id,(SELECT c.title FROM codes c WHERE c.k=a.code) title FROM j1 a) q"""
    pair("J23", "Single scalar code lookup", lookup, scope="30M+900")
    pair(
        "J24",
        "Two scalar code lookups with fallback values",
        """SELECT count(*),count(c.title),count(d.grp),sum(hash(a.id,coalesce(c.title,'?'),coalesce(d.grp,-1)))
        FROM j1 a LEFT JOIN codes c ON a.code=c.k LEFT JOIN codes d ON a.alt_code=d.k""",
        """SELECT count(*),count(title),count(grp),sum(hash(id,nvl(title,'?'),nvl(grp,-1))) FROM (
        SELECT a.id,(SELECT c.title FROM codes c WHERE c.k=a.code) title,
            (SELECT d.grp FROM codes d WHERE d.k=a.alt_code) grp FROM j1 a) q""",
        "30M+900×2",
    )

    filters = """WITH eligible AS (SELECT id FROM j2 WHERE flag<8),
        active AS (SELECT id FROM j3 WHERE flag<7),
        blocked AS (SELECT id FROM j4 WHERE flag<2),
        expired AS (SELECT id FROM j5 WHERE flag=0) """
    pair(
        "J25",
        "WITH, two semi joins and two anti joins",
        filters + facts + """ SEMI JOIN eligible e ON e.id=a.id SEMI JOIN active v ON v.id=a.next_id
        ANTI JOIN blocked b ON b.id=a.id ANTI JOIN expired x ON x.id=a.next_id""",
        filters + facts + """ WHERE EXISTS (SELECT 1 FROM eligible e WHERE e.id=a.id)
        AND EXISTS (SELECT 1 FROM active v WHERE v.id=a.next_id)
        AND NOT EXISTS (SELECT 1 FROM blocked b WHERE b.id=a.id)
        AND NOT EXISTS (SELECT 1 FROM expired x WHERE x.id=a.next_id)""",
        "30M×5",
    )
    stages = """WITH accepted AS (SELECT id FROM j2 WHERE flag<8),
        revoked AS (SELECT id FROM j3 WHERE flag<2),
        enabled AS (SELECT id FROM j5 WHERE flag<7),
        deleted AS (SELECT id FROM j6 WHERE flag=0),
        excluded AS (SELECT id FROM j7 WHERE flag<3), """
    total = "SELECT count(*),sum(a.amount),sum(hash(a.id,a.code)) FROM candidates a"
    pair(
        "J26",
        "Two-stage WITH, three semi joins and three anti joins",
        stages
        + """candidates AS (SELECT a.* FROM j1 a SEMI JOIN accepted b ON a.id=b.id
            ANTI JOIN revoked c ON a.next_id=c.id),
        targets AS (SELECT d.id FROM j4 d SEMI JOIN enabled e ON d.id=e.id
            ANTI JOIN deleted f ON d.next_id=f.id) """
        + total
        + " SEMI JOIN targets t ON a.next_id=t.id ANTI JOIN excluded g ON a.id=g.id",
        stages
        + """candidates AS (SELECT a.* FROM j1 a WHERE EXISTS (SELECT 1 FROM accepted b WHERE b.id=a.id)
            AND NOT EXISTS (SELECT 1 FROM revoked c WHERE c.id=a.next_id)),
        targets AS (SELECT d.id FROM j4 d WHERE EXISTS (SELECT 1 FROM enabled e WHERE e.id=d.id)
            AND NOT EXISTS (SELECT 1 FROM deleted f WHERE f.id=d.next_id)) """
        + total
        + """ WHERE EXISTS (SELECT 1 FROM targets t WHERE t.id=a.next_id)
            AND NOT EXISTS (SELECT 1 FROM excluded g WHERE g.id=a.id)""",
        "30M×7",
    )
    # Keep duplicate and NULL keys on the build sides. NULL alt_code must survive both anti joins.
    codes = """WITH sales AS (SELECT code FROM j2 WHERE code%5<>0 OR code IS NULL),
        stock AS (SELECT code FROM j3 WHERE code%7<>0 OR code IS NULL),
        blocked AS (SELECT code FROM j4 WHERE code%3=0 OR code IS NULL),
        expired AS (SELECT code FROM j5 WHERE code%11=0 OR code IS NULL)
        SELECT count(*),count(a.alt_code),sum(a.amount),sum(hash(a.id,a.code,a.alt_code)) FROM j1 a"""
    pair(
        "J27",
        "Two semi and two anti joins with duplicates and NULL codes",
        codes + """ SEMI JOIN sales b ON a.code=b.code SEMI JOIN stock c ON a.code=c.code
        ANTI JOIN blocked d ON a.alt_code=d.code ANTI JOIN expired e ON a.alt_code=e.code""",
        codes + """ WHERE a.code IN (SELECT code FROM sales) AND a.code IN (SELECT code FROM stock)
        AND NOT EXISTS (SELECT 1 FROM blocked d WHERE d.code=a.alt_code)
        AND NOT EXISTS (SELECT 1 FROM expired e WHERE e.code=a.alt_code)""",
        "30M×5",
    )
    register_ranges(pair)


def register_ranges(pair):
    # On the default planner settings, ten disjoint bands are small enough for
    # piecewise merge but above the nested-loop threshold. Check the actual plan.
    points = """SELECT count(*),countif(t.code=x.a),countif(t.code=x.b),sum(hash(t.id,x.k))
        FROM j1 t JOIN (SELECT k,k*100 a,k*100+99 b FROM codes WHERE k<10) x ON """
    pair(
        "J28",
        "Inner range join with ten adjacent bands and inclusive endpoints",
        points + "t.code>=x.a AND t.code<=x.b",
        points + "t.code BETWEEN x.a AND x.b",
        "30M×10 rows",
    )
    bands = "(SELECT k,k*100 a,k*100+CASE WHEN k%2=0 THEN 119 ELSE 79 END b FROM codes WHERE k<10) x"
    cover = "SELECT count(*),count(t.code),count(x.k),sum(hash(t.id,x.k)) FROM j1 t"
    pair(
        "J29",
        "(+) range join with overlaps, gaps and NULLs",
        cover + f" LEFT JOIN {bands} ON t.code>=x.a AND t.code<=x.b",
        cover + f", {bands} WHERE t.code BETWEEN x.a(+) AND x.b(+)",
        "30M×10 rows",
    )
    # Do not force a quadratic merge candidate scan on two large inputs.
    large = """SELECT count(*),countif(t.next_id=x.a),countif(t.next_id=x.b),sum(hash(t.id,x.id))
        FROM j1 t JOIN (SELECT id,id a,id+1 b FROM j2) x ON """
    pair(
        "J30",
        "Range join with overlapping intervals",
        large + "t.next_id>=x.a AND t.next_id<=x.b",
        large + "t.next_id BETWEEN x.a AND x.b",
        "30M×2",
    )
