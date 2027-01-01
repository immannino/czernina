# Changelog

Versions before 1.0: a minor version may break something, a patch version does not.

## 0.10.0

- Moved to Blood 0.0.30. `sql.Db` is unchanged. No library code changed.

## 0.9.0

- Moved to Blood 0.0.29. `sql.Db` is unchanged.
- `package.blood` lists native link flags in `Ffi.links`, with `macos` and `linux` target
  selectors, in place of the `common`, `macos` and `linux` sections.

## 0.8.0

- Moved to Blood 0.0.28. `sql.Db` is unchanged. No library code changed.

## 0.7.0

- Moved to Blood 0.0.27. `sql.Db` is unchanged. No library code changed.

## 0.6.0

- Moved to Blood 0.0.26. `sql.Db` gained `begin_with_foreign_keys` for SQLite; DuckDB always
  enforces foreign keys, so that call fails with `sql.Error.Usage`.
- `GUIDE.md` builds Arrow columns with `arrow.PrimitiveBuilder`, which replaces `Int64Builder`
  and `Float64Builder`.

## 0.5.3

- `GUIDE.md` shows how to read exact decimals, lists and structs into your own types, work with
  dates and timestamps, divide money exactly, write lists, split a program into helpers, and build
  Arrow batches. No library code changed.

## 0.5.2

- Added `czernina.error_message()`: DuckDB's latest message on this thread, readable after the
  `provide` block has closed.
- Added `GUIDE.md`, with a complete program for each common task, also at `/llms.txt`. Three agents
  new to the library built apps with it, and it covers where they got stuck.
- The programs in `README.md` and `GUIDE.md` are compiled and run by CI. The README's concurrency
  snippet did not compile before.
- A write refused by a read-only database is named in the message, not called `EXECUTE`.
- `scripts/install-duckdb.sh` installs DuckDB on your own machine without replacing a different one.
- An [API reference](https://czernina.ope.cool/api.html) and this changelog on the site.

## 0.5.1

- A duplicate found when a transaction commits is `sql.Error.UniqueViolation`, not `Transaction`
  (likewise foreign key and other constraints).
- The rollback after a failed commit no longer replaces DuckDB's message.
- Added `examples/service.blood`.

## 0.5.0

- Added `append_schema` and `append_schema_in`.
- `query_timeout_ms` now covers bulk appends.
- Breaking only if you implement `czernina.Duckdb`: it has a new operation.

## 0.4.0

- Added `for_each` and `for_each_in`, to read a large result a row at a time.
- Breaking only if you implement `czernina.Duckdb`: it has three new operations.

## 0.3.2

- `sql.exec` on remote (Quack) tables reports changed rows instead of 0.
- Added a Quack example and `SECURITY.md`.

## 0.3.1

- A write conflict between two connections is `sql.Error.Busy`, which `sql.tx_retry` retries.
- Added query timeouts and `open_error()`.

## 0.3.0

**Upgrade from 0.2.0 or 0.1.0: they can lose data.**

- Fixed commits that reported success and wrote nothing, a raw `COMMIT` or `BEGIN` breaking
  transactions, and two DuckDB instances writing to one file.
- `BEGIN`, `COMMIT` and `ROLLBACK` as statements are refused. Use `sql.tx`.
- Added bulk append and `OpenWith`.

## 0.2.0

- Moved to Blood 0.0.23. Added Linux to CI, examples and a maintenance playbook.

## 0.1.0

- First version.
