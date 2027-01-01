# Maintaining Czernina

How to follow Blood and DuckDB releases, and what must be true before a release.

## Support policy

- **Blood:** one version, the pin in `workspace.blood`. Blood makes no compatibility promise before
  1.0, so upgrade to each release rather than skipping several.
- **DuckDB:** the latest 2.0.x. The C shim does not compile against 1.5.6 or older.
- **Platforms:** macOS on Apple Silicon and Linux x86_64 and arm64, all in CI.

| Czernina | Blood | DuckDB |
|---|---|---|
| 0.10.0 | 0.0.30 | 2.0.1 |
| 0.9.0 | 0.0.29 | 2.0.1 |
| 0.8.0 | 0.0.28 | 2.0.1 |
| 0.7.0 | 0.0.27 | 2.0.1 |
| 0.6.0 | 0.0.26 | 2.0.1 |
| 0.5.3 | 0.0.25 | 2.0.1 |
| 0.5.2 | 0.0.25 | 2.0.1 |
| 0.5.1 | 0.0.25 | 2.0.1 |
| 0.5.0 | 0.0.25; 0.0.24 | 2.0.1 |
| 0.4.0 | 0.0.24 | 2.0.1 |
| 0.3.2 | 0.0.24 | 2.0.1 |
| 0.3.1 | 0.0.24; 0.0.23; 0.0.22 (consumer smoke test) | 2.0.1 |
| 0.3.0 | 0.0.23 | 2.0.1 |
| 0.2.0 | 0.0.23, 0.0.22 (consumer smoke test) | 2.0.1 |
| 0.1.0 | 0.0.22, 0.0.23 (consumer smoke test) | 2.0.1 |

## Versions

Czernina has its own semantic version. It does not copy Blood's, so that the number says whether
Czernina's API changed. Before 1.0:

- **Minor** (0.2.0): a breaking change, or a new minimum Blood or DuckDB.
- **Patch** (0.1.1): fixes and additions that work on the same versions.

Never move or delete a published tag: lock files record the commit behind it.

## Where versions are written

| What | Source of truth | Also written in |
|---|---|---|
| Blood | `workspace.blood` | `package.lock`, `README.md`, `site/template.html` |
| DuckDB | `scripts/install-duckdb.sh` (with three checksums) | `README.md`, `site/template.html` |
| Czernina | `version` in `package.blood` and the Git tag | `README.md`, `site/build.py` |

`sh .github/scripts/check-versions.sh` fails when these disagree, and CI runs it.

## When something new is released

The `Upstream` workflow runs every Monday (or from the Actions tab). It compares the latest releases
with the pins, tries a new Blood, and opens one issue per new combination. GitHub turns scheduled
workflows off after 60 days without repository activity; turn it back on from the Actions tab.

### Upgrade Blood

1. Read the release notes and `UPGRADE.md` on the
   [release](https://github.com/anomalyco/blood/releases). Check breaking changes against `ffi`,
   packages, capabilities and `sql`. `api-diff.txt` lists signature changes.
2. Change `toolchain` in `workspace.blood`. `blood` downloads that version on the next command.
3. `blood pkg update`, then `blood rewrite --to NEW --from OLD` (a dry run; add `--apply` if it
   would change files), then `blood check && blood lint && blood test`.
4. Run the four examples, and `blood test --asan` and `--ubsan`. Install the latest released tag
   from an empty folder on the new Blood: if that fails, users need a new release.
5. Reread `blood guide ffi` and `blood guide packages` for changed rules, and check whether
   `pkg/sql` gained operations or types the adapter should implement (`pkg/sql/db.blood`).
6. Update the other places in the table above, and add a compatibility row.

### Upgrade DuckDB

1. Read the [release notes](https://github.com/duckdb/duckdb/releases). Look for C API
   deprecations and new column types: a new type needs a case in `czk_cell`
   (`c/czernina.c`) or it fails with `Decode`.
2. In `scripts/install-duckdb.sh`, change `DUCKDB_VERSION` and all three checksums. Copy them from
   `gh release view vX.Y.Z -R duckdb/duckdb --json assets`.
3. Install the same version locally (see the README) and run the tests.
4. Errors are partly classified by message text (`kind_from_message`). The error tests must pass;
   do not loosen them to get through an upgrade.
5. `czk_cursor_open` calls the deprecated `duckdb_execute_prepared_streaming`. If it is gone, look
   for its replacement. Run `stream.main` and check that its memory use stays flat.
6. Update the docs and the compatibility table.

## Release checklist

- [ ] CI is green on `main`. It compiles and runs the programs in `README.md` and `GUIDE.md`.
- [ ] `version` in `package.blood`, install commands in `README.md` and `site/build.py`, and the
      compatibility table all name the new version, and `CHANGELOG.md` has its entry. Run
      `python3 site/build.py`.
- [ ] `git tag vX.Y.Z && git push origin vX.Y.Z`, then a GitHub release that states the Blood and
      DuckDB versions and any breaking change.
- [ ] From an empty folder, `blood new`, add both packages at the new tag, and run a query.

## Standards

- `blood check` and `blood lint` are clean, with no suppressions added to get there.
- Follow `blood guide style`, `naming` and `traps`.
- Ask for the fewest capabilities. A new one in `package.blood` is a breaking change for consumers.
- All pointer handling stays in `c/czernina.c`. Every handle is freed on every path.
- Every behavior change has a test that runs against real DuckDB. Quack behavior is checked by
  `examples/quack.blood`, which CI runs.
- Pin GitHub Actions to full commit hashes. Dependabot proposes the updates.
- Run `blood test --tsan` on macOS after touching threads or the shim. On Linux it also reports races
  between accesses inside the prebuilt `libduckdb`, which ThreadSanitizer cannot see into; read each
  report for an access made by our code.
- `safety_tests.blood` holds the ways data was once lost or wrongly kept. Never loosen those tests.
- Keep in step: the `CZK_*` and `CELL_*` enums in the shim and their `match` arms in `run.blood`.

## Not done yet

- The site shows DuckDB's logo without the written approval their
  [trademark guidelines](https://duckdb.org/trademark_guidelines) require.
