# Czernina

[DuckDB](https://duckdb.org) for [Blood](https://blood-lang.org): an adapter for Blood's `sql` package, so
`@derive(sql.Row)`, `sql"..."` queries, transactions and migrations work against DuckDB.
Named after the Polish duck blood soup.

Early software for a pre-alpha language. Tested with **Blood 0.0.30** and **DuckDB 2.0.1** on
Apple Silicon (macOS 15) and Linux x86_64 and arm64, all in CI. DuckDB 1.x does not compile.

## Install

1. Install `libduckdb` where the linker looks:

   ```sh
   curl -fsSLO https://raw.githubusercontent.com/immannino/czernina/v0.10.0/scripts/install-duckdb.sh
   sh install-duckdb.sh
   ```

   It downloads DuckDB 2.0.1, verifies it and installs it in `/usr/local`, asking for `sudo` only
   if it needs to. It does not replace a different `libduckdb` unless you pass `--force`.

   On macOS you can use `brew install duckdb` instead, if `brew --prefix` says `/opt/homebrew`. An
   Intel Homebrew under `/usr/local` builds x86_64 libraries, which Blood cannot link.

   On Linux, Blood also needs Clang and `git`. x86_64 needs Clang 16 or newer; arm64 needs Clang 18
   or newer. On macOS, Apple Clang 17 or newer.

2. Add the packages, `sql` first:

   ```sh
   blood pkg add sql --caps Clock
   blood pkg add github:immannino/czernina@v0.10.0 --caps Clock --allow-ffi
   ```

`--allow-ffi` is required because Czernina compiles a C shim ([`c/czernina.c`](c/czernina.c)) and
calls into `libduckdb`. That native code runs with your program's full privileges.

## Use

[`GUIDE.md`](GUIDE.md) has a complete program for each common task, and the mistakes to avoid. It is
also at <https://czernina.ope.cool/llms.txt> for coding agents.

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
                sql.exec_script("CREATE TABLE orders AS SELECT CASE WHEN i % 2 = 0 THEN 'Kraków' ELSE 'Gdańsk' END AS city, i AS amount FROM range(1000) t(i)")?
                let query = "SELECT city, sum(amount) AS total FROM orders WHERE amount >= ? GROUP BY city ORDER BY total DESC"
                for row in sql.query_as<Sales>(query, [sql.int(500)])? {
                    std.sys.Stdio.write_out("${row.city}: ${row.total}\n")?
                }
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

Always provide `czernina.Sys` (the native bindings) together with a database layer:

- `czernina.Memory`: a fresh in-memory database.
- `czernina.Open(path)`: a database file, created if missing.

Both close the database when the `provide` block ends.

Blood lets only `main` and tests open a database. To open one in a helper function or a worker, add
this to your `package.blood`:

<!-- docs: skip -->
```blood
ffi: .Some { value: Ffi {} }
```

It also lets your own code use `std.os.Libc`, so leave it out if you do not need it.

## Bulk append

`czernina.append` loads rows with DuckDB's appender, which is far faster than `INSERT` for large
loads. Columns you leave out get their default. Either every row is written or none is.

<!-- docs: in
namespace doc
struct Dish { id: i64, name: str }
fn f(dishes: Vec<Dish>) -> u64 needs { czernina.Duckdb } fails { sql.Error } {
    SNIPPET
    written
}
-->
```blood
let written = czernina.append("dishes", ["id", "name"], dishes.view_of(), |dish: Dish, mut out: Vec<sql.Val>| {
    out.push(sql.int(dish.id))
    out.push(sql.text(dish.name))
})?
```

It runs in its own transaction, so it fails with `sql.Error.Busy` while another is open. Inside a
transaction, use `czernina.append_in(tx.id(), ...)`. The rows are encoded in memory before writing.

For a table outside the default schema, use `czernina.append_schema("analytics", "events", ...)` or
`append_schema_in`. A dot in a table name is part of the name, so `"analytics.events"` does not work.

## Large results

`sql.query_as` and friends load the whole result. To go through one row at a time, use
`czernina.for_each`:

<!-- docs: in
namespace doc
SNIPPET
-->
```blood
@derive(sql.Row, Copy)
struct Reading { id: i64, celsius: f64 }

fn count_hot() -> u64 needs { czernina.Duckdb } fails { sql.Error } {
    let hot: u64 = 0
    let _ = czernina.for_each("SELECT id, celsius FROM readings", [], |reading: Reading| {
        if reading.celsius > 39.0 { hot = hot + 1 }
    })?
    hot
}
```

In [`examples/stream.blood`](https://github.com/immannino/czernina/blob/main/examples/stream.blood), 5 million rows peaked at 57 MB, against
1.4 GB loading them all (Apple Silicon, release build).

- Only a `SELECT` can be read this way.
- The read owns its connection until it ends: a statement on that database from inside the handler
  fails with `sql.Error.Busy`. To write as you read, open the same file a second time.
- A failure from the handler stops the read and is passed on.
- Inside a transaction, use `czernina.for_each_in(tx.id(), ...)`.
- DuckDB may still hold a lot of data itself for a query that sorts, joins or groups. Limit that
  with the `memory_limit` option.

## Open options

`czernina.OpenWith(path, czernina.Options { ... })` takes `read_only`, `memory_limit`, `threads` and
`external_access` and `query_timeout_ms`. A `path` of `""` is an in-memory database.

See [`examples/`](https://github.com/immannino/czernina/blob/main/examples/README.md) for CSV and Parquet, migrations and transactions, and error handling.

## Concurrency

Blood does not let a `sql.Db` cross threads, so give each worker its own `Open` of the same file.
They share one DuckDB instance, each with its own connection. Keep one `Open` alive for the life of
the program so the instance is not reopened for every worker.

<!-- docs: ffi
namespace doc
SNIPPET
-->
```blood
priv fn record(path: str, id: i64) needs { czernina.Sys } fails { sql.Error } {
    provide { czernina.Open(path) } {
        let _ = sql.tx_retry(1_000, |mut tx: sql.Tx| -> Result<i64, sql.Error> {
            try { tx.exec(sql"UPDATE counters SET n = n + 1 WHERE id = $id")? }
        })?
    }
}
```

When two workers write the same row, one fails with `sql.Error.Busy` and can run again.
`sql.tx_retry` does that with no delay, so be generous: with eight workers updating one row, 3 or 10
attempts lost updates in our tests and 100 did not; 1,000 leaves room. Workers each using `Memory` share nothing.

When two transactions insert the same key, DuckDB accepts both inserts. The one that commits second
fails with `sql.Error.UniqueViolation`, at the commit. That makes a primary key a safe way to ignore
work delivered twice: [`examples/service.blood`](https://github.com/immannino/czernina/blob/main/examples/service.blood) does this with four writers
and a reader on one file.

## Quack (client and server)

DuckDB's [Quack protocol](https://duckdb.org/docs/2.0/quack/overview) needs nothing extra from
Czernina: it is SQL. [`examples/quack.blood`](https://github.com/immannino/czernina/blob/main/examples/quack.blood) runs a server and a client.

```sql
INSTALL quack; LOAD quack;                                      -- downloads the extension once
SELECT auth_token FROM quack_serve('quack:localhost:9494');     -- server
ATTACH 'quack:localhost:9494' AS remote (TOKEN '...');          -- client, another database
```

Reads, writes and `sql.tx` work on `remote.` tables. Keep in mind:

- `czernina.append` does not work on remote tables. Use `INSERT`.
- A remote write whose SQL contains the word `returning`, even in a string, reports 0 changed rows.
- The server runs only while its database is open. In our test, `quack_stop` did not cut off a
  client that was already attached, so do not rely on it to revoke access.
- The server listens on localhost unless told otherwise. Read DuckDB's docs before exposing it.

## Query timeouts

`czernina.OpenWith(path, czernina.Options { query_timeout_ms: 5_000 })` interrupts a query or script
that runs longer and fails it with `sql.Error.Timeout`. Inside a transaction, that ends the
transaction. In `for_each`, the limit applies to each wait on DuckDB, not to the whole read or to
your handler. An append is timed while its rows are written: encoding them and committing are not
counted. `sql.tx_retry` retries a `Timeout`, so keep retried work safe
to repeat.

## Error messages

`sql.Error` carries no text. DuckDB's message is in `czernina.Duckdb.last_error()`, inside the
`provide` block:

<!-- docs: in
namespace doc
fn f() needs { sql.Db, czernina.Duckdb, std.sys.Stdio } {
    SNIPPET
}
-->
```blood
let found: Result<i64, sql.Error> = try sql.scalar<i64>("SELECT * FROM nope", [])
if found.is_err() {
    std.sys.Stdio.eprintln(czernina.Duckdb.last_error())
}
```

`czernina.error_message()` gives the same message for the latest failure on this thread, and still
works after the `provide` block has closed, so one `catch` can report it. It needs only
`czernina.Sys`. A database that cannot be opened fails with `sql.Error.Connection`, and this says
why.

## Types

| DuckDB | `sql.Val` |
|---|---|
| `BOOLEAN` | `Bool` |
| Integers, including `HUGEINT` and `UBIGINT` | `Int`. A value outside `i64` fails with `Decode` |
| `FLOAT`, `DOUBLE` | `Real` |
| `VARCHAR`, `ENUM` | `Text` |
| `BLOB` | `Bytes` |
| Date, time, timestamp, `INTERVAL`, `DECIMAL`, `UUID` | `Text`, as DuckDB prints it |
| `LIST`, `STRUCT`, `MAP`, `ARRAY`, `UNION` and others | Fails with `Decode`. See below |

`sum` over integers returns a `HUGEINT`, which arrives as `Int` when it fits.

To read these into your own types, implement `sql.FromVal`: the [guide](GUIDE.md#your-own-field-types)
does it for exact decimals and for lists.

For nested values, let DuckDB convert them in the query:

- **Best:** select the parts you need, such as `s.id` or `tags[1]`, or `unnest` a list into rows.
- **The whole value:** `CAST(to_json(s) AS VARCHAR)` gives JSON, as `Text`. JSON support is built
  into DuckDB.
- `CAST(s AS VARCHAR)` also works, but gives DuckDB's own format (`{'id': 1}`), which is not JSON.

## Limits

- **Transactions go through `sql`.** `BEGIN`, `COMMIT` and `ROLLBACK` as statements fail with
  `sql.Error.Usage`. A script may use them, but one that leaves a transaction open is rolled back
  and fails with `sql.Error.Transaction`.
- **A failed statement ends the transaction.** `commit` then rolls back and fails with
  `sql.Error.Transaction`, so a successful commit means the data was written.
- **One thread per database.** See [Concurrency](#concurrency).
- **No nested transactions.** DuckDB has no savepoints, so nesting fails with `sql.Error.Usage`.
  `sql.InTx` still works for running `needs { sql.Db }` functions inside one transaction.
- **One connection per database.** While a transaction is open, statements outside it fail with
  `sql.Error.Busy`.
- **One statement per query.** Use `sql.exec_script` for several.
- **`sql` queries copy the whole result** into `sql.Rows`. Use [`for_each`](#large-results) for
  large ones. There are no native Arrow reads; the
  [guide](GUIDE.md#arrow) builds Arrow batches from rows.
- **`sql.Error.Syntax { at }` is always `0`.** It also covers unknown tables and columns.

## Security

Blood's capabilities do not sandbox DuckDB. SQL can read and write files and reach the network
(`COPY`, `read_csv`, extensions), even on `czernina.Memory`. `OpenWith` with `external_access: false`
turns that off, but still never run untrusted SQL: it can read and change the database and use memory
and CPU. Bind values as parameters instead of building them into the query.

## Develop

```sh
blood pkg fetch   # once, on a fresh clone
blood test && blood check && blood lint
(cd examples && blood run quickstart.main)
```

## Website

`site/` is a static page. Edit `site/template.html`, then:

```sh
python3 site/build.py
python3 -m http.server 8765 --directory site
```

Pushes to `main` that change `site/` or `examples/` deploy it to <https://czernina.ope.cool> with GitHub Pages.

## CI

`.github/workflows/ci.yml` checks, lints, tests (also under ASan and UBSan) and runs the examples on Linux
x86_64 and arm64. See [`MAINTAINING.md`](MAINTAINING.md) for upgrades, releases and supported versions.

## More Blood projects

Czernina is made by [Tony Mannino](https://mannino.dev). See the rest of the
[Blood (blood-lang) projects](https://mannino.dev/dev/blood/).

## License

[MIT](LICENSE). The DuckDB name and logo belong to the DuckDB Foundation and are not covered by it.
