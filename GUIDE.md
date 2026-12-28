# Writing apps with Czernina

For people and coding agents. Every `blood` program here is compiled and run in CI. Copy one and
change it. Installation is in the [README](README.md#install). In a project that depends on
Czernina, `blood pkg info czernina` shows where this file and the source were downloaded.

Czernina gives the Blood `sql` package a DuckDB backend. You write `sql.*` calls, and provide two
layers: `czernina.Sys` (the native bindings) and a database (`czernina.Memory`, `czernina.Open(path)`
or `czernina.OpenWith(path, options)`).

## Start here

This is the shape of a program: `czernina.Sys` outside, so that the `catch` can still read DuckDB's
message after the database has closed.

```blood
namespace app

@derive(sql.Row)
struct Sales {
    city: str,
    total: i64,
}

/// Helpers ask for the database they are given. They do not open one.
fn add_order(city: str, amount: i64) needs { sql.Db } fails { sql.Error } {
    let _ = sql.exec("INSERT INTO orders VALUES (?, ?)", [sql.text(city), sql.int(amount)])?
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                sql.exec_script("CREATE TABLE orders(city VARCHAR, amount BIGINT)")?
                add_order("Gdańsk", 40)?
                add_order("Gdańsk", 2)?

                let query = "SELECT city, sum(amount) AS total FROM orders GROUP BY city"
                for row in sql.query_as<Sales>(query, [])? {
                    std.sys.Stdio.write_out("${row.city}: ${row.total}\n")?
                }
                let orders = sql.scalar<i64>("SELECT count(*) FROM orders", [])?
                std.sys.Stdio.write_out("$orders orders\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("app failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

Fields of a `@derive(sql.Row)` struct are matched to columns by name.

Open the database in `main`, and give helpers `needs { sql.Db }`, plus `czernina.Duckdb` for
`append` and `for_each`. A helper that opens a database itself needs
[one more line](#workers-and-helper-functions).

## Writing: transactions, duplicates, bulk loads

`sql"..."` turns each `${value}` into a bound parameter, so it is safe with untrusted input. A plain
string does not: `"... ${value}"` pastes the value into the SQL.

```blood
namespace writes

struct Dish {
    id: i64,
    name: str,
}

/// Add a dish, or report that its id is taken.
fn add(id: i64, name: str) -> bool needs { sql.Db } fails { sql.Error } {
    let done: Result<(), sql.Error> = try sql.tx(|mut tx: sql.Tx| {
        let _ = tx.exec(sql"INSERT INTO dishes VALUES (${id}, ${name})")?
    })
    match done {
        .Ok(_) => true,
        .Err(.UniqueViolation) => false,
        .Err(e) => fail e,
    }
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                sql.exec_script("CREATE TABLE dishes(id BIGINT PRIMARY KEY, name VARCHAR)")?
                let first = add(1, "czernina")?
                let second = add(1, "pierogi")?
                std.sys.Stdio.write_out("added: $first, then: $second\n")?

                // Far faster than INSERT for many rows. All rows are written, or none.
                let more: Vec<Dish> = [Dish { id: 2, name: "żurek" }, Dish { id: 3, name: "bigos" }]
                let written = czernina.append("dishes", ["id", "name"], more.view_of(), |d: Dish, mut out: Vec<sql.Val>| {
                    out.push(sql.int(d.id))
                    out.push(sql.text(d.name))
                })?
                std.sys.Stdio.write_out("appended $written\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("writes failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

The two ways to pass values do not mix: `sql.exec` takes a string and a list, and a `sql"..."`
query runs with its own `.exec()`, `.query_as<T>()` or `.query_one<T>()`, or with `tx.exec` in a
transaction.

<!-- docs: in
namespace doc
fn f(id: i64, name: str) needs { sql.Db } fails { sql.Error } {
    SNIPPET
}
-->
```blood
let _ = sql.exec("INSERT INTO dishes VALUES (?, ?)", [sql.int(id), sql.text(name)])?
let _ = sql"INSERT INTO dishes VALUES (${id}, ${name})".exec()?
```

Inside an open transaction, append with `czernina.append_in(tx.id(), ...)`. For a table in another
schema use `append_schema("schema", "table", ...)`.

## Large results

`sql.query_as` loads every row. `czernina.for_each` holds one batch at a time.

```blood
namespace large

@derive(sql.Row, Copy)
struct Reading {
    id: i64,
    celsius: f64,
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                let hot: u64 = 0
                let read = czernina.for_each(
                    "SELECT i AS id, (i % 400) / 10.0 AS celsius FROM range(100000) t(i)",
                    [],
                    |r: Reading| { if r.celsius > 39.0 { hot = hot + 1 } },
                )?
                std.sys.Stdio.write_out("$hot of $read were hot\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("large failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

The handler cannot run another statement on the same database: it fails with `sql.Error.Busy`.

## A database file, with options

```blood
namespace files

fn migrations() -> Vec<sql.Migration> {
    [sql.Migration { version: 1, name: "notes", up: "CREATE TABLE notes(body VARCHAR)" }]
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            let options = czernina.Options { memory_limit: "512MB", threads: 2, query_timeout_ms: 5_000 }
            provide { czernina.OpenWith("notes.duckdb", options) } {
                let _ = sql.migrate(migrations().view_of())?
                let _ = sql.exec("INSERT INTO notes VALUES (?)", [sql.text("hello")])?
                let count = sql.scalar<i64>("SELECT count(*) FROM notes", [])?
                std.sys.Stdio.write_out("$count note(s)\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("files failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

`Open(path)` creates the file if it is missing. Other options: `read_only`, and `external_access:
false` to stop SQL from touching other files or the network. Turn that off for SQL you did not write.

## Money, dates and references

`DECIMAL` and `DATE` go in as text and come out as `str`. Sums and products of decimals stay exact
in SQL, but **`/` gives a `DOUBLE`**. To divide money exactly, work in whole cents with `//`.

```blood
namespace money

@derive(sql.Row)
struct Spend {
    customer: str,
    total: str,
    latest: str,
}

struct Order {
    id: i64,
    customer: str,
    amount: str,
    placed: str,
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                sql.exec_script("""
                    CREATE TABLE customers(name VARCHAR PRIMARY KEY);
                    CREATE TABLE orders(
                        id BIGINT PRIMARY KEY,
                        customer VARCHAR REFERENCES customers(name),
                        amount DECIMAL(10, 2),
                        placed DATE
                    );
                    INSERT INTO customers VALUES ('Ada');
                    """)?

                let _ = sql.exec(
                    "INSERT INTO orders VALUES (?, ?, CAST(? AS DECIMAL(10, 2)), CAST(? AS DATE))",
                    [sql.int(1), sql.text("Ada"), sql.text("19.90"), sql.text("2026-03-01")],
                )?

                // The appender converts text to the column's type.
                let more: Vec<Order> = [Order { id: 2, customer: "Ada", amount: "0.10", placed: "2026-03-02" }]
                let _ = czernina.append("orders", ["id", "customer", "amount", "placed"], more.view_of(), |o: Order, mut out: Vec<sql.Val>| {
                    out.push(sql.int(o.id))
                    out.push(sql.text(o.customer))
                    out.push(sql.text(o.amount))
                    out.push(sql.text(o.placed))
                })?

                let unknown: Result<i64, sql.Error> = try sql.exec("INSERT INTO orders VALUES (3, 'Nobody', 1, '2026-03-03')", [])
                match unknown {
                    .Err(.ForeignKeyViolation) => std.sys.Stdio.write_out("no such customer\n")?,
                    _ => std.sys.Stdio.write_out("unexpected\n")?,
                }

                // 7 days of a 31-day month at 19.90, rounded half up, in cents. No floating point.
                let cents = sql.scalar<i64>("SELECT (CAST(19.90 * 100 AS BIGINT) * 7 * 2 + 31) // (31 * 2)", [])?
                let dividing = sql.scalar<str>("SELECT typeof(19.90 / 31)", [])?
                std.sys.Stdio.write_out("prorated: $cents cents; / gives $dividing\n")?

                let query = "SELECT customer, sum(amount) AS total, max(placed) AS latest FROM orders GROUP BY customer"
                for s in sql.query_as<Spend>(query, [])? {
                    std.sys.Stdio.write_out("${s.customer}: ${s.total}, latest ${s.latest}\n")?
                }
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("money failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

## Your own field types

A field can be any type that implements `sql.FromVal`, and a parameter any type with `sql.ToVal`.
Use that for exact decimals (Blood's `decimal` package), for your own date type, and for lists and
structs, which you read as JSON.

Add the decimal package with `blood pkg add decimal`.

```blood
namespace typed

/// An exact amount. DuckDB sends `DECIMAL` as text.
struct Money {
    value: decimal.Decimal,
}

impl sql.FromVal for Money {
    fn from_val(v: sql.Val) -> Money fails { sql.Error } {
        let Option.Some(text) = v.as_str() else { fail sql.Error.Decode }
        let parsed: Option<decimal.Decimal> = try decimal.Decimal.parse(text.to_owned())
        let Option.Some(value) = parsed else { fail sql.Error.Decode }
        Money { value: value }
    }
}

/// A list column, selected as `CAST(to_json(tags) AS VARCHAR)`.
struct Tags {
    items: Vec<str>,
}

impl sql.FromVal for Tags {
    fn from_val(v: sql.Val) -> Tags fails { sql.Error } {
        let Option.Some(text) = v.as_str() else { fail sql.Error.Decode }
        let parsed: Option<Vec<str>> = try std.json.decode<Vec<str>>(text.to_owned())
        let Option.Some(items) = parsed else { fail sql.Error.Decode }
        Tags { items: items }
    }
}

/// A date that binds as a parameter.
struct Date {
    year: i64,
    month: i64,
    day: i64,
}

impl sql.ToVal for Date {
    fn to_val(d: Date) -> sql.Val fails { sql.Error } {
        sql.text("${d.year}-${d.month}-${d.day}")
    }
}

/// A struct column, decoded from its JSON.
@derive(std.Json)
struct Cook {
    name: str,
    years: i64,
}

@derive(sql.Row)
struct Dish {
    name: str,
    price: Money,
    tags: Tags,
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                sql.exec_script("""
                    CREATE TABLE dishes(name VARCHAR, price DECIMAL(10, 2), tags VARCHAR[], added DATE);
                    INSERT INTO dishes VALUES ('czernina', 19.90, ['soup', 'duck'], '2026-03-01'),
                                              ('pierogi', 0.10, [], '2026-03-05');
                    """)?

                let since = Date { year: 2026, month: 3, day: 1 }
                let query = "SELECT name, price, CAST(to_json(tags) AS VARCHAR) AS tags FROM dishes WHERE added >= CAST(? AS DATE) ORDER BY name"
                for dish in sql.query_as<Dish>(query, [sql.ToVal.to_val(since)?])? {
                    std.sys.Stdio.write_out("${dish.name}: ${dish.price.value.to_str()}, ${dish.tags.items.len()} tag(s)\n")?
                }

                let json = sql.scalar<str>("SELECT CAST(to_json({name: 'Ada', years: 7}) AS VARCHAR)", [])?
                let cook: Option<Cook> = try std.json.decode<Cook>(json)
                let Option.Some(chef) = cook else { fail sql.Error.Decode }

                // Writing a list: bind it as JSON text and cast it back.
                let features: Vec<str> = ["soup", "duck"]
                sql.exec_script("CREATE TABLE menus(features VARCHAR[])")?
                let _ = sql.exec("INSERT INTO menus VALUES (CAST(CAST(? AS JSON) AS VARCHAR[]))", [sql.text(std.json.encode(features))])?
                let second = sql.scalar<str>("SELECT features[2] FROM menus", [])?
                std.sys.Stdio.write_out("second feature: $second\n")?

                // A timestamp as microseconds since 1970, and back.
                let at = sql.scalar<i64>("SELECT epoch_us(TIMESTAMP '2026-03-01 12:30:00')", [])?
                let back = sql.scalar<str>("SELECT CAST(make_timestamp(?) AS VARCHAR)", [sql.int(at)])?
                std.sys.Stdio.write_out("${chef.name} cooked for ${chef.years} years, until $back\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("typed failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

A `TIMESTAMP` is easiest as a number: select `epoch_us(at)` into an `i64`, and bind it back with
`make_timestamp(?)`. For a struct column, decode its JSON into a `@derive(std.Json)` struct.

## Arrow

Czernina has no native Arrow reads. Blood's `arrow` package builds Arrow arrays and writes Arrow
files, so fill its builders from `for_each`. It has no decimal builder, so send amounts as text or
whole cents. Add it with `blood pkg add arrow`. To hand data to
another tool, `COPY ... TO 'out.parquet'` is simpler and needs no Blood code.

```blood
namespace to_arrow

@derive(sql.Row, Copy)
struct Reading {
    id: i64,
    celsius: f64,
}

fn schema() -> arrow.Schema {
    let fields: Vec<arrow.Field> = [
        arrow.Field.new("id", arrow.DataType.Int64, false),
        arrow.Field.new("celsius", arrow.DataType.Float64, false),
    ]
    arrow.Schema.new(move fields)
}

/// The rows of `query` as one Arrow record batch.
fn read_batch(query: str) -> arrow.RecordBatch needs { czernina.Duckdb } fails { sql.Error, arrow.Error } {
    let ids = arrow.PrimitiveBuilder.new<i64>()
    let temps = arrow.PrimitiveBuilder.new<f64>()
    let _ = czernina.for_each(query, [], |r: Reading| {
        ids.append(r.id)
        temps.append(r.celsius)
    })?
    let columns: Vec<arrow.Array> = [ids.finish(), temps.finish()]
    arrow.RecordBatch.new(schema(), move columns)?
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                let batch = read_batch("SELECT i AS id, i / 10.0::DOUBLE AS celsius FROM range(1000) t(i)")?
                std.sys.Stdio.write_out("${batch.num_rows()} rows, ${batch.num_columns()} columns\n")?

                // The bytes of an Arrow IPC file, ready to write or send.
                let writer = arrow.FileWriter.new(schema())?
                writer.write_batch(batch)?
                let file = writer.finish()?
                std.sys.Stdio.write_out("IPC file: ${file.len() > 0}\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("to_arrow failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

## Files and command-line arguments

DuckDB reads and writes CSV, JSON and Parquet itself. **Bind paths with `?`**, never paste them into
the SQL. A bound path is still a pattern: `*`, `?` and `[` match several files, so refuse them in
paths you did not choose. A file that cannot be read fails with `sql.Error.Connection`.

```blood
namespace files_cli

@derive(sql.Row)
struct Latency {
    path: str,
    p95: f64,
}

@derive(sql.Row)
struct Tag {
    tag: str,
    seen: i64,
}

fn is_pattern(path: str) -> bool {
    path.contains("*") || path.contains("?") || path.contains("[")
}

/// Load `input` into the database, report on it, and export the report.
fn report(input: str) needs { sql.Db, std.sys.Stdio } fails { sql.Error, std.sys.IoError } {
    let _ = sql.exec("""
        CREATE OR REPLACE TABLE requests AS
        SELECT * FROM read_json(?, format = 'newline_delimited',
            columns = {path: 'VARCHAR', latency: 'DOUBLE', tags: 'VARCHAR[]', "user": 'STRUCT(id BIGINT)'})
        """, [sql.text(input)])?

    let slow = "SELECT path, quantile_cont(latency, 0.95) AS p95 FROM requests GROUP BY path ORDER BY path"
    for l in sql.query_as<Latency>(slow, [])? {
        std.sys.Stdio.write_out("${l.path}: p95 ${l.p95}\n")?
    }
    // Lists become rows with unnest; struct fields are read with a dot.
    let tags = "SELECT tag, count(*) AS seen FROM (SELECT unnest(tags) AS tag FROM requests) GROUP BY tag ORDER BY tag"
    for t in sql.query_as<Tag>(tags, [])? {
        std.sys.Stdio.write_out("${t.tag}: ${t.seen}\n")?
    }
    let users = sql.scalar<i64>("SELECT count(DISTINCT \"user\".id) FROM requests", [])?
    std.sys.Stdio.write_out("$users users\n")?

    let _ = sql.exec("COPY (SELECT path, count(*) AS n FROM requests GROUP BY path) TO (?) (FORMAT parquet)", [sql.text("summary.parquet")])?
}

pub fn main() -> u8 needs { std.sys.Stdio, std.sys.Env } {
    let args = std.os.args()
    let given = args.len() > 0
    let input = if given { args[0].clone() } else { "requests.jsonl" }
    if is_pattern(input) {
        std.sys.Stdio.eprintln("give one file, not a pattern")
        return 2
    }
    provide { czernina.Sys } {
        try {
            provide { czernina.Open("web.duckdb") } {
                if !given {
                    // Make something to read.
                    sql.exec_script("""
                        COPY (SELECT '/p' || (i % 3) AS path, (i % 100)::DOUBLE AS latency,
                                     ['web', 'eu'] AS tags, {id: i % 7} AS "user"
                              FROM range(1000) t(i)) TO 'requests.jsonl' (FORMAT json)
                        """)?
                }
                report(input)?
            }
            // Reopened without write access, a write is refused with `Usage`.
            provide { czernina.OpenWith("web.duckdb", czernina.Options { read_only: true }) } {
                let write: Result<i64, sql.Error> = try sql.exec("DELETE FROM requests", [])
                std.sys.Stdio.write_out("write refused: ${write.is_err()}\n")?
            }
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("files_cli failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

For SQL or paths from someone you do not trust, open with `external_access: false`, which stops SQL
from reading or writing other files at all.

## Workers and helper functions

Blood lets only `main` and tests open a database. To open one anywhere else, your `package.blood`
needs this line, which also lets your code use `std.os.Libc`:

<!-- docs: skip -->
```blood
ffi: .Some { value: Ffi {} }
```

A database cannot cross threads, so each worker opens the same file. Keep one open in the caller
for as long as the workers run.

<!-- docs: ffi -->
```blood
namespace workers

/// One worker's job, on its own connection.
fn record(id: i64) -> bool needs { czernina.Sys } {
    let done: Result<(), sql.Error> = try {
        provide { czernina.Open("counters.duckdb") } {
            let _ = sql.tx_retry(1_000, |mut tx: sql.Tx| -> Result<i64, sql.Error> {
                try { tx.exec(sql"UPDATE counter SET n = n + 1")? }
            })?
        }
    }
    done.is_ok()
}

priv fn run_workers() -> i64 needs { czernina.Sys, std.tasks.Tasks } fails { sql.Error } {
    provide { czernina.Open("counters.duckdb") } {
        sql.exec_script("CREATE OR REPLACE TABLE counter(n BIGINT); INSERT INTO counter VALUES (0)")?
        let _ = std.tasks.for_n_bounded(40, 4, |i: u64| -> bool { record(i.to_i64()) })
        sql.scalar<i64>("SELECT n FROM counter", [])?
    }
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys, std.tasks.Tasks = std.tasks.PoolTasks } {
        try {
            let total = run_workers()?
            std.sys.Stdio.write_out("counted to $total\n")?
            0
        } catch {
            _ => {
                std.sys.Stdio.eprintln("workers failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

`error_message()` is per thread: read it on the thread where the failure happened. When two
transactions write the same row, one fails with `sql.Error.Busy`, and `sql.tx_retry` runs it again.
[`examples/service.blood`](https://github.com/immannino/czernina/blob/main/examples/service.blood) is a fuller version.

## A job queue

Each worker claims a job with one `UPDATE ... RETURNING`. Two workers that pick the same job
collide, one gets `Busy`, and `sql.tx_retry` runs its claim again, so each job runs once. A bad job
is recorded and the worker carries on. The caller reports progress from a channel.

Join a forked task on every path: no `?` between `fork` and `Task.join`.

<!-- docs: ffi -->
```blood
namespace queue

@derive(sql.Row)
struct Job {
    id: i64,
    payload: str,
}

/// Take one pending job, or `.None` when there are none left.
fn claim() -> Option<Job> needs { sql.Db } fails { sql.Error } {
    sql.tx_retry(1_000, |mut tx: sql.Tx| -> Result<Option<Job>, sql.Error> {
        try {
            tx.query_opt<Job>(sql"UPDATE jobs SET state = 'running' WHERE id = (SELECT min(id) FROM jobs WHERE state = 'pending') RETURNING id, payload")?
        }
    })?
}

fn finish(id: i64, state: str, detail: str) needs { sql.Db } fails { sql.Error } {
    let _ = sql.tx_retry(1_000, |mut tx: sql.Tx| -> Result<i64, sql.Error> {
        try { tx.exec(sql"UPDATE jobs SET state = ${state}, detail = ${detail} WHERE id = ${id}")? }
    })?
}

fn work(path: str, progress: std.sync.Channel<i64>) -> bool needs { czernina.Sys } {
    let done: Result<(), sql.Error> = try {
        provide { czernina.Open(path) } {
            loop {
                match claim()? {
                    .Some(job) => {
                        if job.payload == "" {
                            finish(job.id, "failed", "empty payload")?
                        } else {
                            finish(job.id, "done", "${job.payload.len()} bytes")?
                        }
                        let _ = progress.send(job.id)
                    }
                    .None => break,
                }
            }
        }
    }
    done.is_ok()
}

priv fn run(path: str) -> i64 needs { czernina.Sys, std.tasks.Tasks, std.sys.Stdio } fails { sql.Error } {
    provide { czernina.Open(path) } {
        sql.exec_script("""
            CREATE OR REPLACE TABLE jobs(id BIGINT PRIMARY KEY, payload VARCHAR, state VARCHAR, detail VARCHAR);
            INSERT INTO jobs SELECT i, CASE WHEN i % 25 = 0 THEN '' ELSE 'job ' || i END, 'pending', NULL FROM range(100) t(i);
            """)?

        let progress: std.sync.Channel<i64> = std.sync.Channel.new(0)
        scope {
            let workers = fork {
                let _ = std.tasks.for_n_bounded(4, 4, |_w: u64| -> bool { work(path, progress) })
                std.sync.Channel.close(progress)
            }
            let finished: u64 = 0
            loop {
                let next: Result<i64, std.sync.ChannelClosed> = try progress.recv()
                if next.is_err() { break }
                finished += 1
                if finished % 50 == 0 {
                    let _: Option<()> = try std.sys.Stdio.write_out("$finished jobs finished\n")
                }
            }
            std.tasks.Task.join_ok(move workers)
        }
        std.sync.Channel.release(move progress)

        sql.scalar<i64>("SELECT count(*) FROM jobs WHERE state IN ('done', 'failed')", [])?
    }
}

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys, std.tasks.Tasks = std.tasks.PoolTasks } {
        try {
            let settled = run("queue.duckdb")?
            std.sys.Stdio.write_out("$settled of 100 jobs settled\n")?
            if settled == 100 { 0 } else { 1 }
        } catch {
            _ => {
                std.sys.Stdio.eprintln("queue failed: ${czernina.error_message()}")
                1
            }
        }
    }
}
```

If a worker dies, its job stays `running`; decide how your app takes it back.

## Errors

`sql.Error` carries no text. `czernina.error_message()` has DuckDB's message.

| `sql.Error` | Usual cause |
|---|---|
| `Syntax` | Bad SQL, or a table or column that does not exist. `at` is always 0 |
| `UniqueViolation`, `ForeignKeyViolation`, `Constraint` | A constraint refused the data |
| `Decode` | A value does not fit the field: too big for `i64`, a `NULL`, or a list or struct |
| `Busy` | Another transaction or `for_each` holds the database, or two writers collided |
| `Timeout` | `query_timeout_ms` passed |
| `Usage` | Several statements in one call, `BEGIN` or `COMMIT` as SQL, or a write to a read-only database |
| `Transaction` | An earlier statement in the transaction failed, so it was rolled back |
| `Connection` | The database could not be opened, or a file named in a query could not be read |

## Pitfalls

**DuckDB values**

- Dates, times, timestamps, `DECIMAL` and `UUID` arrive as `str`. Bind them as `sql.text`, and
  `CAST(? AS DATE)` where DuckDB cannot tell the type.
- Lists, structs and maps fail with `Decode`. Select the parts (`s.id`, `tags[1]`), `unnest` them,
  or use `CAST(to_json(s) AS VARCHAR)`.
- A column that can be `NULL` needs an `Option<T>` field.

**Czernina**

- One statement per call. Use `sql.exec_script` for several.
- `BEGIN` and `COMMIT` are refused. Use `sql.tx`. Transactions do not nest: DuckDB has no savepoints.
- Use `sql.exec_script` for DDL and `sql.exec` for statements with parameters.

**Blood syntax that other languages get wrong**

- Type arguments follow the name: `sql.scalar<i64>(...)`, not `scalar::<i64>`.
- Parameters are a list: `[sql.int(1), sql.text("a")]`.
- Interpolate with `"${value}"`. There are no f-strings and no `println`: write with
  `std.sys.Stdio.write_out`.
- `??` binds looser than `==`: write `(a ?? b) == c`.

Every `ld: warning: search path '/opt/homebrew/lib' not found` is harmless: Czernina looks for
`libduckdb` there and in `/usr/local/lib`.

`blood map --sig 'czernina.*'` lists the whole API, and `blood guide` explains the language.
