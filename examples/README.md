# Examples

Run these from this folder. They use the Czernina in the checkout above, so install `libduckdb`
first (see the [main README](../README.md#install)).

| Command | Shows |
|---|---|
| `blood run quickstart.main` | An in-memory database, a bound parameter, rows decoded into a struct |
| `blood run analytics.main` | SQL straight over [`data/orders.csv`](data/orders.csv), exported to Parquet |
| `blood run ledger.main` | A database file, migrations, and a transaction that rolls back |
| `blood run stream.main` | Reading 5 million rows one at a time |
| `blood run service.main` | Writer threads and a reader on one file, redelivered batches stored once, a query timeout |
| `blood run errors.main` | Matching on `sql.Error` and reading DuckDB's message |
| `blood run quack.main` | A Quack server and client over localhost (downloads DuckDB's `quack` extension once) |

`ledger.main` keeps `ledger.duckdb` between runs, so balances carry over. Delete the file to start
again.
