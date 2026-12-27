# Writing apps with Czernina

For people and coding agents. Every `blood` program here is compiled and run in CI. Copy one and
change it. Installation is in the [README](README.md#install).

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

pub fn main() -> u8 needs { std.sys.Stdio } {
    provide { czernina.Sys } {
        try {
            provide { czernina.Memory } {
                sql.exec_script("CREATE TABLE orders(city VARCHAR, amount BIGINT)")?
                let _ = sql.exec("INSERT INTO orders VALUES (?, ?)", [sql.text("Gdańsk"), sql.int(40)])?

                let city = "Gdańsk"
                let _ = sql.exec("INSERT INTO orders VALUES (?, ?)", [sql.text(city), sql.int(2)])?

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
[`examples/service.blood`](examples/service.blood) is a fuller version.

## Errors

`sql.Error` carries no text. `czernina.error_message()` has DuckDB's message.

| `sql.Error` | Usual cause |
|---|---|
| `Syntax` | Bad SQL, or a table or column that does not exist. `at` is always 0 |
| `UniqueViolation`, `ForeignKeyViolation`, `Constraint` | A constraint refused the data |
| `Decode` | A value does not fit the field: too big for `i64`, a `NULL`, or a list or struct |
| `Busy` | Another transaction or `for_each` holds the database, or two writers collided |
| `Timeout` | `query_timeout_ms` passed |
| `Usage` | Several statements in one call, or `BEGIN` or `COMMIT` as SQL |
| `Transaction` | An earlier statement in the transaction failed, so it was rolled back |
| `Connection` | The database could not be opened |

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

`blood map --sig 'czernina.*'` lists the whole API, and `blood guide` explains the language.
