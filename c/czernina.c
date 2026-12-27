/*
 * C shim between Blood and DuckDB's C API.
 *
 * A fetched Blood package cannot hold `std.Unsafe`, so it cannot read foreign memory.
 * Everything that dereferences a DuckDB pointer therefore lives here: Blood sees only
 * opaque handles, scalars, and copies into its own buffers.
 */
/* For duckdb_execute_prepared_streaming, the only way to read a result without DuckDB holding
 * all of it. It is deprecated with no replacement, and `czk_cursor_open` is its one caller. */
#define DUCKDB_API_ALLOW_DEPRECATED 1
#include <duckdb.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* Keep in step with `error_from_kind` in run.blood. */
enum {
    CZK_OK = 0, CZK_CONNECTION, CZK_BUSY, CZK_TIMEOUT, CZK_UNIQUE, CZK_FOREIGN_KEY,
    CZK_CONSTRAINT, CZK_SYNTAX, CZK_DECODE, CZK_TRANSACTION, CZK_USAGE, CZK_INTERNAL
};

/* Keep in step with `read_cell` in run.blood. */
enum { CELL_NULL = 0, CELL_BOOL, CELL_INT, CELL_REAL, CELL_TEXT, CELL_BYTES, CELL_UNSUPPORTED, CELL_OVERFLOW };

typedef struct czk_call czk_call;

typedef struct {
    duckdb_database db;
    duckdb_connection con;
    pthread_mutex_t lock; /* guards `tx`, `next_tx`, `last_error`, and execution order */
    uint64_t tx;          /* id of the open transaction, 0 when none */
    uint64_t next_tx;
    char *last_error;
    int poisoned;         /* the open transaction must not commit */
    czk_call *cursor;     /* the open streaming read, which owns the connection */
    uint64_t next_cursor;

    /* Query timeout. `watch` guards the fields below; the thread exists when `timeout_ms` is set. */
    uint64_t timeout_ms;
    pthread_t watchdog;
    pthread_mutex_t watch;
    pthread_cond_t wake;
    struct timespec deadline;
    int running;          /* a statement or an append is executing and has a deadline */
    int expired;          /* that deadline has passed */
    int closing;
} czk_db;

struct czk_call {
    czk_db *db;
    uint64_t cursor_id; /* set on the call kept in `db->cursor` */
    duckdb_prepared_statement stmt;
    duckdb_result result;
    int has_result;
    int has_rows;
    int returning;   /* the SQL mentions RETURNING, so a `Count` result is not a change count */
    duckdb_data_chunk chunk;
    idx_t row;       /* next row within `chunk` */
    idx_t ncols;
    int err_kind;
    char *err;
    uint64_t tx_id;  /* set by czk_begin */
    duckdb_appender appender; /* set by czk_appender */
    idx_t appended;           /* rows ended on `appender` */
    uint64_t append_tx;       /* transaction `appender` writes into */
    int finished;             /* `appender` closed without error */
    int timed;                /* the query timeout is running for `appender` */
    /* current cell */
    int64_t cell_int;
    double cell_real;
    const char *cell_ptr;
    size_t cell_len;
    char *cell_owned; /* DuckDB-allocated text backing `cell_ptr`, if any */
};

#define DB(h) ((czk_db *)(uintptr_t)(h))
#define CALL(h) ((czk_call *)(uintptr_t)(h))

/* ---- small helpers ------------------------------------------------------ */

static char *copy_str(const uint8_t *p, size_t len) {
    char *s = malloc(len + 1);
    if (!s) return NULL;
    if (len) memcpy(s, p, len);
    s[len] = 0;
    return s;
}

static size_t copy_out(const char *src, size_t len, uint8_t *out, size_t cap) {
    size_t n = len < cap ? len : cap;
    if (n) memcpy(out, src, n);
    return n;
}

/* The last failure on this thread, readable after its database has closed. */
static __thread char thread_error[4096];

static void remember(const char *message) {
    size_t n = strlen(message);
    if (n >= sizeof thread_error) {
        n = sizeof thread_error - 1;
        while (n > 0 && ((unsigned char)message[n] & 0xC0) == 0x80) n--; /* whole characters only */
    }
    memcpy(thread_error, message, n);
    thread_error[n] = 0;
}

static void fail(czk_call *c, int kind, const char *message) {
    if (c->err_kind != CZK_OK) return;
    c->err_kind = kind;
    free(c->err);
    c->err = strdup(message ? message : "unknown DuckDB error");
    remember(c->err ? c->err : "");
    pthread_mutex_lock(&c->db->lock);
    free(c->db->last_error);
    c->db->last_error = strdup(c->err ? c->err : "");
    pthread_mutex_unlock(&c->db->lock);
}

static int has(const char *haystack, const char *needle) {
    return haystack && strstr(haystack, needle) != NULL;
}

static int constraint_kind(const char *message) {
    if (has(message, "Duplicate key") || has(message, "duplicate key") || has(message, "PRIMARY KEY or UNIQUE"))
        return CZK_UNIQUE;
    if (has(message, "foreign key")) return CZK_FOREIGN_KEY;
    return CZK_CONSTRAINT;
}

/* Two connections wrote the same thing. The loser can run again, so it is `Busy`. */
static int is_write_conflict(const char *message) {
    return has(message, "Conflict on") || has(message, "write-write conflict");
}

/* A duplicate that only shows when two transactions commit is reported as a transaction error. */
static int failed_commit_on_constraint(const char *message) {
    return has(message, "Failed to commit") && has(message, "constraint");
}

/* Statement extraction and preparation report only a message, prefixed by its class. */
static int kind_from_message(const char *message) {
    if (is_write_conflict(message)) return CZK_BUSY;
    if (failed_commit_on_constraint(message)) return constraint_kind(message);
    if (has(message, "Parser Error") || has(message, "Binder Error") || has(message, "Catalog Error") ||
        has(message, "syntax error"))
        return CZK_SYNTAX;
    if (has(message, "Constraint Error")) return constraint_kind(message);
    if (has(message, "TransactionContext") || has(message, "Transaction")) return CZK_TRANSACTION;
    if (has(message, "Conversion Error") || has(message, "Out of Range Error")) return CZK_DECODE;
    if (has(message, "IO Error")) return CZK_CONNECTION;
    if (has(message, "Invalid Input Error")) return CZK_USAGE;
    return CZK_SYNTAX;
}

static int kind_from_type(duckdb_error_type type, const char *message) {
    if (is_write_conflict(message)) return CZK_BUSY;
    if (failed_commit_on_constraint(message)) return constraint_kind(message);
    switch (type) {
    case DUCKDB_ERROR_CONSTRAINT: return constraint_kind(message);
    case DUCKDB_ERROR_PARSER:
    case DUCKDB_ERROR_SYNTAX:
    case DUCKDB_ERROR_BINDER:
    case DUCKDB_ERROR_CATALOG: return CZK_SYNTAX;
    case DUCKDB_ERROR_CONVERSION:
    case DUCKDB_ERROR_OUT_OF_RANGE:
    case DUCKDB_ERROR_MISMATCH_TYPE:
    case DUCKDB_ERROR_DECIMAL: return CZK_DECODE;
    case DUCKDB_ERROR_TRANSACTION: return CZK_TRANSACTION;
    case DUCKDB_ERROR_INVALID_INPUT:
    case DUCKDB_ERROR_PARAMETER_NOT_RESOLVED:
    case DUCKDB_ERROR_PARAMETER_NOT_ALLOWED: return CZK_USAGE;
    case DUCKDB_ERROR_IO:
    case DUCKDB_ERROR_CONNECTION: return CZK_CONNECTION;
    case DUCKDB_ERROR_INTERRUPT: return CZK_TIMEOUT;
    default: return CZK_INTERNAL;
    }
}

static czk_call *new_call(czk_db *db) {
    czk_call *c = calloc(1, sizeof *c);
    if (!c) abort();
    c->db = db;
    return c;
}

/* ---- query timeout ------------------------------------------------------ */

/* Deadlines use the monotonic clock, so that setting the wall clock cannot move them.
 * macOS cannot put a condition variable on that clock and waits for a duration instead. */
static void wait_until(czk_db *db, const struct timespec *deadline) {
#ifdef __APPLE__
    struct timespec now, left;
    clock_gettime(CLOCK_MONOTONIC, &now);
    left.tv_sec = deadline->tv_sec - now.tv_sec;
    left.tv_nsec = deadline->tv_nsec - now.tv_nsec;
    if (left.tv_nsec < 0) { left.tv_nsec += 1000000000L; left.tv_sec--; }
    if (left.tv_sec >= 0) pthread_cond_timedwait_relative_np(&db->wake, &db->watch, &left);
#else
    pthread_cond_timedwait(&db->wake, &db->watch, deadline);
#endif
}

static int passed(const struct timespec *deadline) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec > deadline->tv_sec || (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec);
}

static void *watch_queries(void *arg) {
    czk_db *db = arg;
    pthread_mutex_lock(&db->watch);
    while (!db->closing) {
        if (!db->running) {
            pthread_cond_wait(&db->wake, &db->watch);
        } else if (passed(&db->deadline)) {
            /* Interrupt under `watch`, so that it cannot land on a later statement. Repeat,
             * because a script resets the flag as it starts each statement. */
            db->expired = 1;
            duckdb_interrupt(db->con);
            clock_gettime(CLOCK_MONOTONIC, &db->deadline);
            db->deadline.tv_nsec += 10000000L;
            if (db->deadline.tv_nsec >= 1000000000L) { db->deadline.tv_nsec -= 1000000000L; db->deadline.tv_sec++; }
        } else {
            wait_until(db, &db->deadline);
        }
    }
    pthread_mutex_unlock(&db->watch);
    return NULL;
}

static int start_watchdog(czk_db *db) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
#ifndef __APPLE__
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
    pthread_mutex_init(&db->watch, NULL);
    pthread_cond_init(&db->wake, &attr);
    pthread_condattr_destroy(&attr);
    return pthread_create(&db->watchdog, NULL, watch_queries, db) == 0;
}

static void set_running(czk_db *db, int running) {
    if (!db->timeout_ms) return;
    pthread_mutex_lock(&db->watch);
    db->running = running;
    if (running) {
        db->expired = 0;
        clock_gettime(CLOCK_MONOTONIC, &db->deadline);
        db->deadline.tv_sec += (time_t)(db->timeout_ms / 1000);
        db->deadline.tv_nsec += (long)(db->timeout_ms % 1000) * 1000000L;
        if (db->deadline.tv_nsec >= 1000000000L) { db->deadline.tv_nsec -= 1000000000L; db->deadline.tv_sec++; }
    }
    pthread_cond_signal(&db->wake);
    pthread_mutex_unlock(&db->watch);
}

/* ---- database ----------------------------------------------------------- */

/* Why the last open on this thread failed. */
static __thread char open_error[1024];

static void set_open_error(const char *message) {
    snprintf(open_error, sizeof open_error, "%s", message ? message : "DuckDB could not open the database");
    remember(open_error);
}

/* `settings` is a run of NUL-terminated name, value pairs. */
static int apply_settings(duckdb_config config, const uint8_t *settings, size_t len) {
    const char *p = (const char *)settings, *end = p + len;
    while (p < end) {
        const char *name = p, *nul = memchr(p, 0, (size_t)(end - p));
        if (!nul) return 0;
        const char *value = nul + 1;
        nul = memchr(value, 0, (size_t)(end - value));
        if (!nul) return 0;
        if (duckdb_set_config(config, name, value) != DuckDBSuccess) {
            snprintf(open_error, sizeof open_error, "invalid value for setting %s: %s", name, value);
            remember(open_error);
            return 0;
        }
        p = nul + 1;
    }
    return 1;
}

/* Two instances of one database file in a process would write over each other, so files are
 * opened through DuckDB's instance cache and share one instance. */
static duckdb_instance_cache instances;
static pthread_once_t instances_once = PTHREAD_ONCE_INIT;

static void create_instances(void) { instances = duckdb_create_instance_cache(); }

/* Every in-memory database stays separate. */
static int open_database(const char *path, duckdb_database *out, duckdb_config config) {
    char *error = NULL;
    duckdb_state state = DuckDBError;
    if (!*path || strncmp(path, ":memory:", 8) == 0) {
        state = duckdb_open_ext(path, out, config, &error);
    } else {
        pthread_once(&instances_once, create_instances);
        if (instances) state = duckdb_get_or_create_from_cache(instances, path, out, config, &error);
    }
    if (state != DuckDBSuccess) set_open_error(error);
    duckdb_free(error);
    return state == DuckDBSuccess;
}

uint64_t czk_open(const uint8_t *path, size_t len, const uint8_t *settings, size_t settings_len,
                  uint64_t timeout_ms) {
    duckdb_config config = NULL;
    open_error[0] = 0;
    if (len && memchr(path, 0, len)) {
        set_open_error("path contains a NUL byte");
        return 0;
    }
    czk_db *db = calloc(1, sizeof *db);
    char *p = copy_str(path, len);
    if (!db || !p) goto fail_alloc;
    if (duckdb_create_config(&config) != DuckDBSuccess || !apply_settings(config, settings, settings_len)) goto fail_alloc;
    if (!open_database(p, &db->db, config)) goto fail_alloc;
    if (duckdb_connect(db->db, &db->con) != DuckDBSuccess) {
        duckdb_close(&db->db);
        goto fail_alloc;
    }
    pthread_mutex_init(&db->lock, NULL);
    db->timeout_ms = timeout_ms;
    if (timeout_ms && !start_watchdog(db)) {
        set_open_error("could not start the query timeout thread");
        duckdb_disconnect(&db->con);
        duckdb_close(&db->db);
        goto fail_alloc;
    }
    duckdb_destroy_config(&config);
    free(p);
    return (uint64_t)(uintptr_t)db;
fail_alloc:
    duckdb_destroy_config(&config);
    free(p);
    free(db);
    return 0;
}

size_t czk_thread_error_len(void) { return strlen(thread_error); }

size_t czk_thread_error_copy(uint8_t *out, size_t cap) {
    return copy_out(thread_error, strlen(thread_error), out, cap);
}

size_t czk_open_error_len(void) { return strlen(open_error); }

size_t czk_open_error_copy(uint8_t *out, size_t cap) { return copy_out(open_error, strlen(open_error), out, cap); }

void czk_free(uint64_t h);

static void close_cursor(czk_db *db) {
    pthread_mutex_lock(&db->lock);
    czk_call *cursor = db->cursor;
    db->cursor = NULL;
    pthread_mutex_unlock(&db->lock);
    if (cursor) czk_free((uint64_t)(uintptr_t)cursor);
}

void czk_close(uint64_t h) {
    czk_db *db = DB(h);
    close_cursor(db);
    if (db->timeout_ms) {
        pthread_mutex_lock(&db->watch);
        db->closing = 1;
        pthread_cond_signal(&db->wake);
        pthread_mutex_unlock(&db->watch);
        pthread_join(db->watchdog, NULL);
        pthread_mutex_destroy(&db->watch);
        pthread_cond_destroy(&db->wake);
    }
    duckdb_disconnect(&db->con); /* rolls back an open transaction */
    duckdb_close(&db->db);
    pthread_mutex_destroy(&db->lock);
    free(db->last_error);
    free(db);
}

size_t czk_last_error_len(uint64_t h) {
    czk_db *db = DB(h);
    pthread_mutex_lock(&db->lock);
    size_t n = db->last_error ? strlen(db->last_error) : 0;
    pthread_mutex_unlock(&db->lock);
    return n;
}

size_t czk_last_error_copy(uint64_t h, uint8_t *out, size_t cap) {
    czk_db *db = DB(h);
    pthread_mutex_lock(&db->lock);
    size_t n = db->last_error ? copy_out(db->last_error, strlen(db->last_error), out, cap) : 0;
    pthread_mutex_unlock(&db->lock);
    return n;
}

/* Record a message for an error that Blood detected itself. */
void czk_note(uint64_t h, const uint8_t *message, size_t len) {
    czk_db *db = DB(h);
    char *copy = copy_str(message, len);
    if (copy) remember(copy);
    pthread_mutex_lock(&db->lock);
    free(db->last_error);
    db->last_error = copy;
    pthread_mutex_unlock(&db->lock);
}

/* ---- statements --------------------------------------------------------- */

/* `tx` 0 is autocommit. Called with `db->lock` held; returns an error kind. */
static int check_scope(const czk_db *db, uint64_t tx, const char **message) {
    if (db->cursor) {
        *message = "a streaming read is open on this database";
        return CZK_BUSY;
    }
    if (tx == 0 && db->tx != 0) {
        *message = "a transaction is open on this database";
        return CZK_BUSY;
    }
    if (tx != 0 && tx != db->tx) {
        *message = "that transaction is no longer open";
        return CZK_TRANSACTION;
    }
    return CZK_OK;
}

/* Whether the connection is inside a transaction that nothing here opened. Rolls it back.
 * Called with `db->lock` held while `db->tx` is 0. */
static int roll_back_stray(czk_db *db) {
    duckdb_result r;
    int stray = duckdb_query(db->con, "BEGIN TRANSACTION", &r) != DuckDBSuccess;
    duckdb_destroy_result(&r);
    duckdb_query(db->con, "ROLLBACK", &r);
    duckdb_destroy_result(&r);
    return stray;
}

static int mentions_returning(const char *text) {
    for (; *text; text++)
        if (strncasecmp(text, "returning", 9) == 0) return 1;
    return 0;
}

/* Prepare exactly one statement. `duckdb_prepare` alone would run every statement but the
 * last as a side effect, so count them first. */
uint64_t czk_prepare(uint64_t h, uint64_t tx, const uint8_t *sql, size_t len) {
    czk_call *c = new_call(DB(h));
    char *text = copy_str(sql, len);
    if (!text) { fail(c, CZK_INTERNAL, "out of memory"); return (uint64_t)(uintptr_t)c; }
    if (len && memchr(sql, 0, len)) {
        fail(c, CZK_USAGE, "SQL contains a NUL byte");
        free(text);
        return (uint64_t)(uintptr_t)c;
    }
    c->returning = mentions_returning(text);
    int kind = CZK_OK;
    const char *message = NULL;
    duckdb_extracted_statements extracted = NULL;
    /* A statement that fails to prepare aborts whatever transaction is open, so one from
     * outside that transaction must not reach the connection at all. */
    pthread_mutex_lock(&c->db->lock);
    kind = check_scope(c->db, tx, &message);
    if (kind == CZK_OK) {
        idx_t n = duckdb_extract_statements(c->db->con, text, &extracted);
        if (n == 0) {
            message = duckdb_extract_statements_error(extracted);
            kind = message ? kind_from_message(message) : CZK_USAGE;
            if (!message) message = "no SQL statement";
        } else if (n != 1) {
            kind = CZK_USAGE;
            message = "expected one SQL statement; use exec_script for several";
        } else if (duckdb_prepare_extracted_statement(c->db->con, extracted, 0, &c->stmt) != DuckDBSuccess) {
            message = duckdb_prepare_error(c->stmt);
            kind = kind_from_message(message);
        } else if (duckdb_prepared_statement_type(c->stmt) == DUCKDB_STATEMENT_TYPE_TRANSACTION) {
            kind = CZK_USAGE;
            message = "BEGIN, COMMIT and ROLLBACK are not statements here; use sql.tx";
        }
    }
    pthread_mutex_unlock(&c->db->lock);
    if (kind != CZK_OK) fail(c, kind, message);
    duckdb_destroy_extracted(&extracted);
    free(text);
    return (uint64_t)(uintptr_t)c;
}

uint64_t czk_param_count(uint64_t h) {
    czk_call *c = CALL(h);
    return c->err_kind == CZK_OK ? duckdb_nparams(c->stmt) : 0;
}

#define BIND(expr)                                                                      \
    do {                                                                                \
        czk_call *c = CALL(h);                                                          \
        if (c->err_kind == CZK_OK && (expr) != DuckDBSuccess)                           \
            fail(c, CZK_USAGE, "could not bind parameter");                             \
    } while (0)

void czk_bind_null(uint64_t h, uint64_t i) { BIND(duckdb_bind_null(c->stmt, i)); }
void czk_bind_bool(uint64_t h, uint64_t i, int64_t v) { BIND(duckdb_bind_boolean(c->stmt, i, v != 0)); }
void czk_bind_int(uint64_t h, uint64_t i, int64_t v) { BIND(duckdb_bind_int64(c->stmt, i, v)); }
void czk_bind_real(uint64_t h, uint64_t i, double v) { BIND(duckdb_bind_double(c->stmt, i, v)); }
void czk_bind_text(uint64_t h, uint64_t i, const uint8_t *p, size_t len) {
    BIND(duckdb_bind_varchar_length(c->stmt, i, len ? (const char *)p : "", len));
}
void czk_bind_blob(uint64_t h, uint64_t i, const uint8_t *p, size_t len) {
    BIND(duckdb_bind_blob(c->stmt, i, len ? (const void *)p : (const void *)"", len));
}

/* ---- execution ---------------------------------------------------------- */

/* Statements run as prepared statements, so DuckDB calls a refused write an "EXECUTE". Say
 * which statement it was. */
static void fail_execution(czk_call *c, int kind, const char *message) {
    const char *generic = "of type \"EXECUTE\"";
    const char *at = c->stmt && message ? strstr(message, generic) : NULL;
    const char *name = NULL;
    if (at) {
        switch (duckdb_prepared_statement_type(c->stmt)) {
        case DUCKDB_STATEMENT_TYPE_INSERT: name = "INSERT"; break;
        case DUCKDB_STATEMENT_TYPE_UPDATE: name = "UPDATE"; break;
        case DUCKDB_STATEMENT_TYPE_DELETE: name = "DELETE"; break;
        case DUCKDB_STATEMENT_TYPE_CREATE: name = "CREATE"; break;
        case DUCKDB_STATEMENT_TYPE_ALTER: name = "ALTER"; break;
        case DUCKDB_STATEMENT_TYPE_DROP: name = "DROP"; break;
        default: break;
        }
    }
    if (!name) {
        fail(c, kind, message);
        return;
    }
    char better[1024];
    snprintf(better, sizeof better, "%.*sof type \"%s\"%s", (int)(at - message), message, name, at + strlen(generic));
    fail(c, kind, better);
}

static void take_result(czk_call *c, duckdb_state state) {
    c->has_result = 1;
    if (state != DuckDBSuccess) {
        const char *m = duckdb_result_error(&c->result);
        fail_execution(c, kind_from_type(duckdb_result_error_type(&c->result), m), m);
        return;
    }
    c->has_rows = duckdb_result_return_type(c->result) == DUCKDB_RESULT_TYPE_QUERY_RESULT;
    c->ncols = c->has_rows ? duckdb_column_count(&c->result) : 0;
}

void czk_execute(uint64_t h, uint64_t tx) {
    czk_call *c = CALL(h);
    if (c->err_kind != CZK_OK) return;
    const char *message = NULL;
    duckdb_state state = DuckDBError;
    pthread_mutex_lock(&c->db->lock);
    int scope = check_scope(c->db, tx, &message);
    if (scope == CZK_OK) {
        set_running(c->db, 1);
        state = duckdb_execute_prepared(c->stmt, &c->result);
        set_running(c->db, 0);
    }
    pthread_mutex_unlock(&c->db->lock);
    if (scope != CZK_OK) fail(c, scope, message);
    else take_result(c, state);
}

/* ---- streaming reads ---------------------------------------------------- */

/* Run a prepared and bound `SELECT` without materializing it. On success the statement and
 * result move to `db->cursor`, and the returned serial number names them. */
uint64_t czk_cursor_open(uint64_t h, uint64_t tx) {
    czk_call *c = CALL(h);
    czk_db *db = c->db;
    if (c->err_kind != CZK_OK) return 0;
    /* Stopping part way must not be able to leave a write half done. */
    if (duckdb_prepared_statement_type(c->stmt) != DUCKDB_STATEMENT_TYPE_SELECT) {
        fail(c, CZK_USAGE, "only a SELECT can be streamed");
        return 0;
    }
    czk_call *kept = new_call(db);
    const char *message = NULL;
    duckdb_state state = DuckDBError;
    pthread_mutex_lock(&db->lock);
    int scope = check_scope(db, tx, &message);
    if (scope == CZK_OK) {
        set_running(db, 1);
        state = duckdb_execute_prepared_streaming(c->stmt, &c->result);
        set_running(db, 0);
    }
    pthread_mutex_unlock(&db->lock);
    if (scope != CZK_OK) fail(c, scope, message);
    else take_result(c, state);
    if (c->err_kind != CZK_OK) {
        free(kept);
        return 0;
    }
    *kept = *c;
    c->stmt = NULL;
    c->has_result = 0;
    c->has_rows = 0;
    pthread_mutex_lock(&db->lock);
    uint64_t id = kept->cursor_id = ++db->next_cursor;
    db->cursor = kept;
    pthread_mutex_unlock(&db->lock);
    return id;
}

/* The open cursor's call, or 0 when `id` does not name it. */
uint64_t czk_cursor(uint64_t h, uint64_t id) {
    czk_db *db = DB(h);
    pthread_mutex_lock(&db->lock);
    czk_call *cursor = db->cursor && db->cursor->cursor_id == id ? db->cursor : NULL;
    pthread_mutex_unlock(&db->lock);
    return (uint64_t)(uintptr_t)cursor;
}

void czk_cursor_close(uint64_t h, uint64_t id) {
    if (czk_cursor(h, id)) close_cursor(DB(h));
}

uint64_t czk_script(uint64_t h, const uint8_t *sql, size_t len) {
    czk_call *c = new_call(DB(h));
    char *text = copy_str(sql, len);
    if (!text) { fail(c, CZK_INTERNAL, "out of memory"); return (uint64_t)(uintptr_t)c; }
    if (len && memchr(sql, 0, len)) {
        fail(c, CZK_USAGE, "SQL contains a NUL byte");
    } else {
        const char *message = NULL;
        duckdb_state state = DuckDBError;
        int stray = 0;
        pthread_mutex_lock(&c->db->lock);
        int scope = check_scope(c->db, 0, &message);
        if (scope == CZK_OK) {
            set_running(c->db, 1);
            state = duckdb_query(c->db->con, text, &c->result);
            set_running(c->db, 0);
            stray = roll_back_stray(c->db);
        }
        pthread_mutex_unlock(&c->db->lock);
        if (scope != CZK_OK) fail(c, scope, message);
        else {
            take_result(c, state);
            if (stray) fail(c, CZK_TRANSACTION, "the script left a transaction open; it was rolled back");
        }
    }
    free(text);
    return (uint64_t)(uintptr_t)c;
}

/* Run a transaction-control statement with `db->lock` held. */
static duckdb_state control(czk_call *c, const char *sql) {
    if (c->has_result) duckdb_destroy_result(&c->result);
    c->has_result = 1;
    return duckdb_query(c->db->con, sql, &c->result);
}

uint64_t czk_begin(uint64_t h, int64_t read_only) {
    czk_call *c = new_call(DB(h));
    czk_db *db = c->db;
    pthread_mutex_lock(&db->lock);
    if (db->cursor) {
        pthread_mutex_unlock(&db->lock);
        fail(c, CZK_BUSY, "a streaming read is open on this database");
        return (uint64_t)(uintptr_t)c;
    }
    if (db->tx != 0) {
        pthread_mutex_unlock(&db->lock);
        fail(c, CZK_BUSY, "a transaction is already open on this database");
        return (uint64_t)(uintptr_t)c;
    }
    duckdb_state state = control(c, read_only ? "BEGIN TRANSACTION READ ONLY" : "BEGIN TRANSACTION");
    if (state == DuckDBSuccess) c->tx_id = db->tx = ++db->next_tx;
    pthread_mutex_unlock(&db->lock);
    if (state != DuckDBSuccess) take_result(c, state);
    return (uint64_t)(uintptr_t)c;
}

uint64_t czk_finish(uint64_t h, uint64_t tx, int64_t commit) {
    czk_call *c = new_call(DB(h));
    czk_db *db = c->db;
    const char *message = NULL;
    /* Ending the transaction discards a read left open, so that this can never be refused. */
    if (tx != 0 && tx == db->tx) close_cursor(db);
    pthread_mutex_lock(&db->lock);
    int scope = tx == 0 ? CZK_TRANSACTION : check_scope(db, tx, &message);
    duckdb_state state = DuckDBError;
    char *error = NULL;
    duckdb_error_type type = DUCKDB_ERROR_TRANSACTION;
    int aborted = 0;
    if (scope == CZK_OK && commit) {
        /* DuckDB reports success for COMMIT on an aborted transaction and keeps nothing. */
        aborted = db->poisoned || control(c, "SELECT 1") != DuckDBSuccess;
        if (aborted) control(c, "ROLLBACK");
    }
    if (scope == CZK_OK && !aborted) {
        state = control(c, commit ? "COMMIT" : "ROLLBACK");
        if (state != DuckDBSuccess) {
            const char *m = duckdb_result_error(&c->result);
            error = strdup(m ? m : "transaction failed");
            type = duckdb_result_error_type(&c->result);
            control(c, "ROLLBACK"); /* never leave the connection inside a dead transaction */
        }
    }
    if (scope == CZK_OK) {
        db->tx = 0;
        db->poisoned = 0;
    }
    pthread_mutex_unlock(&db->lock);
    if (scope == CZK_TRANSACTION && !commit && tx != 0) {
        /* `sql.tx` rolls back after a failed commit. The transaction is already gone, and
         * recording that would replace the message that says why the commit failed. */
        c->err_kind = scope;
        c->err = strdup(message);
    } else if (scope != CZK_OK) fail(c, scope, message ? message : "no open transaction");
    else if (aborted) fail(c, CZK_TRANSACTION, "a statement failed in this transaction, so it was rolled back");
    else if (state != DuckDBSuccess) fail(c, kind_from_type(type, error), error);
    free(error);
    return (uint64_t)(uintptr_t)c;
}

uint64_t czk_tx_id(uint64_t h) { return CALL(h)->tx_id; }

/* ---- bulk append -------------------------------------------------------- */

static void fail_appender(czk_call *c) {
    duckdb_error_data data = duckdb_appender_error_data(c->appender);
    const char *m = duckdb_error_data_message(data);
    fail(c, kind_from_type(duckdb_error_data_error_type(data), m), m);
    duckdb_destroy_error_data(&data);
}

/* The watchdog only helps while DuckDB is working, so rows buffered between flushes are
 * checked against the deadline here. */
static void check_deadline(czk_call *c) {
    if (!c->timed || c->err_kind != CZK_OK) return;
    pthread_mutex_lock(&c->db->watch);
    int expired = c->db->expired;
    pthread_mutex_unlock(&c->db->watch);
    if (expired) fail(c, CZK_TIMEOUT, "the append took longer than the query timeout");
}

static void stop_timing(czk_call *c) {
    if (c->timed) set_running(c->db, 0);
    c->timed = 0;
}

/* Appending is only allowed inside the open transaction, so that a failure can undo it.
 * An empty `schema` means the default one. */
uint64_t czk_appender(uint64_t h, uint64_t tx, const uint8_t *schema, size_t schema_len,
                      const uint8_t *table, size_t len) {
    czk_call *c = new_call(DB(h));
    char *name = copy_str(table, len);
    char *space = copy_str(schema, schema_len);
    const char *message = NULL;
    if (!name || !space) {
        fail(c, CZK_INTERNAL, "out of memory");
    } else if ((len && memchr(table, 0, len)) || (schema_len && memchr(schema, 0, schema_len))) {
        fail(c, CZK_USAGE, "schema or table name contains a NUL byte");
    } else {
        pthread_mutex_lock(&c->db->lock);
        int scope = tx == 0 ? CZK_TRANSACTION : check_scope(c->db, tx, &message);
        pthread_mutex_unlock(&c->db->lock);
        if (scope != CZK_OK) fail(c, scope, message ? message : "no open transaction");
        else {
            c->append_tx = tx;
            if (duckdb_appender_create(c->db->con, schema_len ? space : NULL, name, &c->appender) != DuckDBSuccess) {
                fail_appender(c);
            } else if (c->db->timeout_ms) {
                set_running(c->db, 1);
                c->timed = 1;
            }
        }
    }
    free(space);
    free(name);
    return (uint64_t)(uintptr_t)c;
}

void czk_append_column(uint64_t h, const uint8_t *column, size_t len) {
    czk_call *c = CALL(h);
    if (c->err_kind != CZK_OK) return;
    char *name = copy_str(column, len);
    if (!name || (len && memchr(column, 0, len))) fail(c, CZK_USAGE, "invalid column name");
    else if (duckdb_appender_add_column(c->appender, name) != DuckDBSuccess) fail_appender(c);
    free(name);
}

#define APPEND(expr)                                              \
    do {                                                          \
        czk_call *c = CALL(h);                                    \
        if (c->err_kind == CZK_OK && (expr) != DuckDBSuccess)     \
            fail_appender(c);                                     \
    } while (0)

void czk_append_null(uint64_t h) { APPEND(duckdb_append_null(c->appender)); }
void czk_append_bool(uint64_t h, int64_t v) { APPEND(duckdb_append_bool(c->appender, v != 0)); }
void czk_append_int(uint64_t h, int64_t v) { APPEND(duckdb_append_int64(c->appender, v)); }
void czk_append_real(uint64_t h, double v) { APPEND(duckdb_append_double(c->appender, v)); }
void czk_append_text(uint64_t h, const uint8_t *p, size_t len) {
    APPEND(duckdb_append_varchar_length(c->appender, len ? (const char *)p : "", len));
}
void czk_append_blob(uint64_t h, const uint8_t *p, size_t len) {
    APPEND(duckdb_append_blob(c->appender, len ? (const void *)p : (const void *)"", len));
}
void czk_append_end_row(uint64_t h) {
    APPEND(duckdb_appender_end_row(c->appender));
    check_deadline(CALL(h));
    if (CALL(h)->err_kind == CZK_OK) CALL(h)->appended++;
}

/* Write everything still buffered. Returns the number of rows appended. */
int64_t czk_append_finish(uint64_t h) {
    check_deadline(CALL(h));
    APPEND(duckdb_appender_close(c->appender));
    stop_timing(CALL(h));
    CALL(h)->finished = CALL(h)->err_kind == CZK_OK;
    return CALL(h)->err_kind == CZK_OK ? (int64_t)CALL(h)->appended : 0;
}

/* ---- results ------------------------------------------------------------ */

int64_t czk_error_kind(uint64_t h) { return CALL(h)->err_kind; }

/* A write to a remote table (Quack) comes back as an ordinary result holding one `Count`
 * row, and `duckdb_rows_changed` says 0. */
static int is_count_row(czk_call *c) {
    duckdb_statement_type type = duckdb_prepared_statement_type(c->stmt);
    return (type == DUCKDB_STATEMENT_TYPE_INSERT || type == DUCKDB_STATEMENT_TYPE_UPDATE ||
            type == DUCKDB_STATEMENT_TYPE_DELETE || type == DUCKDB_STATEMENT_TYPE_MERGE_INTO) &&
           !c->returning && c->has_rows && c->ncols == 1 &&
           duckdb_column_type(&c->result, 0) == DUCKDB_TYPE_BIGINT &&
           strcmp(duckdb_column_name(&c->result, 0), "Count") == 0;
}

/* Consumes the result's rows, so it is only for statements whose rows are not read. */
int64_t czk_changes(uint64_t h) {
    czk_call *c = CALL(h);
    if (!c->has_result || c->err_kind != CZK_OK) return 0;
    if (!is_count_row(c)) return (int64_t)duckdb_rows_changed(&c->result);
    int64_t changes = 0;
    duckdb_data_chunk chunk = duckdb_fetch_chunk(c->result);
    if (chunk && duckdb_data_chunk_get_size(chunk) == 1)
        changes = *(const int64_t *)duckdb_vector_get_data(duckdb_data_chunk_get_vector(chunk, 0));
    duckdb_destroy_data_chunk(&chunk);
    return changes;
}

uint64_t czk_column_count(uint64_t h) { return CALL(h)->ncols; }

size_t czk_column_name_len(uint64_t h, uint64_t col) {
    czk_call *c = CALL(h);
    return col < c->ncols ? strlen(duckdb_column_name(&c->result, col)) : 0;
}

size_t czk_column_name_copy(uint64_t h, uint64_t col, uint8_t *out, size_t cap) {
    czk_call *c = CALL(h);
    if (col >= c->ncols) return 0;
    const char *name = duckdb_column_name(&c->result, col);
    return copy_out(name, strlen(name), out, cap);
}

/* Advance to the next row. Returns 0 at the end. */
int64_t czk_next_row(uint64_t h) {
    czk_call *c = CALL(h);
    if (!c->has_rows) return 0;
    while (!c->chunk || c->row >= duckdb_data_chunk_get_size(c->chunk)) {
        if (c->chunk) duckdb_destroy_data_chunk(&c->chunk);
        if (c->cursor_id) {
            pthread_mutex_lock(&c->db->lock);
            set_running(c->db, 1);
            c->chunk = duckdb_fetch_chunk(c->result);
            set_running(c->db, 0);
            pthread_mutex_unlock(&c->db->lock);
        } else {
            c->chunk = duckdb_fetch_chunk(c->result);
        }
        c->row = 0;
        if (!c->chunk) {
            c->has_rows = 0;
            const char *m = duckdb_result_error(&c->result);
            if (m) fail(c, kind_from_type(duckdb_result_error_type(&c->result), m), m);
            return 0;
        }
    }
    c->row++;
    return 1;
}

static int set_int(czk_call *c, int64_t v) { c->cell_int = v; return CELL_INT; }
static int set_real(czk_call *c, double v) { c->cell_real = v; return CELL_REAL; }

static int set_string(czk_call *c, duckdb_string_t *s, int kind) {
    c->cell_ptr = duckdb_string_t_data(s);
    c->cell_len = duckdb_string_t_length(*s);
    return kind;
}

static int set_owned(czk_call *c, char *text) {
    if (!text) return CELL_UNSUPPORTED;
    c->cell_owned = text;
    c->cell_ptr = text;
    c->cell_len = strlen(text);
    return CELL_TEXT;
}

/* Let DuckDB format a temporal, decimal, interval or UUID value the way it prints it. */
static int set_value(czk_call *c, duckdb_value v) {
    char *text = duckdb_get_varchar(v);
    duckdb_destroy_value(&v);
    return set_owned(c, text);
}

static int set_hugeint(czk_call *c, duckdb_hugeint v) {
    if (v.upper == 0 && v.lower <= (uint64_t)INT64_MAX) return set_int(c, (int64_t)v.lower);
    if (v.upper == -1 && v.lower > (uint64_t)INT64_MAX) return set_int(c, (int64_t)v.lower);
    return CELL_OVERFLOW;
}

static int set_decimal(czk_call *c, duckdb_logical_type type, const void *data, idx_t r) {
    duckdb_decimal d;
    d.width = duckdb_decimal_width(type);
    d.scale = duckdb_decimal_scale(type);
    int64_t small = 0;
    switch (duckdb_decimal_internal_type(type)) {
    case DUCKDB_TYPE_SMALLINT: small = ((const int16_t *)data)[r]; break;
    case DUCKDB_TYPE_INTEGER: small = ((const int32_t *)data)[r]; break;
    case DUCKDB_TYPE_BIGINT: small = ((const int64_t *)data)[r]; break;
    case DUCKDB_TYPE_HUGEINT:
        d.value = ((const duckdb_hugeint *)data)[r];
        return set_value(c, duckdb_create_decimal(d));
    default: return CELL_UNSUPPORTED;
    }
    d.value.lower = (uint64_t)small;
    d.value.upper = small < 0 ? -1 : 0;
    return set_value(c, duckdb_create_decimal(d));
}

static int set_enum(czk_call *c, duckdb_logical_type type, const void *data, idx_t r) {
    idx_t index;
    switch (duckdb_enum_internal_type(type)) {
    case DUCKDB_TYPE_UTINYINT: index = ((const uint8_t *)data)[r]; break;
    case DUCKDB_TYPE_USMALLINT: index = ((const uint16_t *)data)[r]; break;
    case DUCKDB_TYPE_UINTEGER: index = ((const uint32_t *)data)[r]; break;
    default: return CELL_UNSUPPORTED;
    }
    return set_owned(c, duckdb_enum_dictionary_value(type, index));
}

#define AT(T) (((const T *)data)[r])

/* Load column `col` of the current row and return its cell kind. */
int64_t czk_cell(uint64_t h, uint64_t col) {
    czk_call *c = CALL(h);
    if (c->cell_owned) { duckdb_free(c->cell_owned); c->cell_owned = NULL; }
    c->cell_ptr = NULL;
    c->cell_len = 0;
    if (!c->chunk || col >= c->ncols || c->row == 0) return CELL_UNSUPPORTED;

    idx_t r = c->row - 1;
    duckdb_vector vector = duckdb_data_chunk_get_vector(c->chunk, col);
    uint64_t *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(validity, r)) return CELL_NULL;
    void *data = duckdb_vector_get_data(vector);
    duckdb_logical_type type = duckdb_column_logical_type(&c->result, col);
    int kind = CELL_UNSUPPORTED;

    switch (duckdb_get_type_id(type)) {
    case DUCKDB_TYPE_SQLNULL: kind = CELL_NULL; break;
    case DUCKDB_TYPE_BOOLEAN: c->cell_int = AT(bool); kind = CELL_BOOL; break;
    case DUCKDB_TYPE_TINYINT: kind = set_int(c, AT(int8_t)); break;
    case DUCKDB_TYPE_SMALLINT: kind = set_int(c, AT(int16_t)); break;
    case DUCKDB_TYPE_INTEGER: kind = set_int(c, AT(int32_t)); break;
    case DUCKDB_TYPE_BIGINT: kind = set_int(c, AT(int64_t)); break;
    case DUCKDB_TYPE_UTINYINT: kind = set_int(c, AT(uint8_t)); break;
    case DUCKDB_TYPE_USMALLINT: kind = set_int(c, AT(uint16_t)); break;
    case DUCKDB_TYPE_UINTEGER: kind = set_int(c, AT(uint32_t)); break;
    case DUCKDB_TYPE_UBIGINT:
        kind = AT(uint64_t) <= (uint64_t)INT64_MAX ? set_int(c, (int64_t)AT(uint64_t)) : CELL_OVERFLOW;
        break;
    case DUCKDB_TYPE_HUGEINT: kind = set_hugeint(c, AT(duckdb_hugeint)); break;
    case DUCKDB_TYPE_UHUGEINT: {
        duckdb_uhugeint v = AT(duckdb_uhugeint);
        kind = v.upper == 0 && v.lower <= (uint64_t)INT64_MAX ? set_int(c, (int64_t)v.lower) : CELL_OVERFLOW;
        break;
    }
    case DUCKDB_TYPE_FLOAT: kind = set_real(c, AT(float)); break;
    case DUCKDB_TYPE_DOUBLE: kind = set_real(c, AT(double)); break;
    case DUCKDB_TYPE_VARCHAR: kind = set_string(c, (duckdb_string_t *)data + r, CELL_TEXT); break;
    case DUCKDB_TYPE_BLOB: kind = set_string(c, (duckdb_string_t *)data + r, CELL_BYTES); break;
    case DUCKDB_TYPE_DATE: kind = set_value(c, duckdb_create_date(AT(duckdb_date))); break;
    case DUCKDB_TYPE_TIME: kind = set_value(c, duckdb_create_time(AT(duckdb_time))); break;
    case DUCKDB_TYPE_TIME_NS: kind = set_value(c, duckdb_create_time_ns(AT(duckdb_time_ns))); break;
    case DUCKDB_TYPE_TIME_TZ: kind = set_value(c, duckdb_create_time_tz_value(AT(duckdb_time_tz))); break;
    case DUCKDB_TYPE_TIMESTAMP: kind = set_value(c, duckdb_create_timestamp(AT(duckdb_timestamp))); break;
    case DUCKDB_TYPE_TIMESTAMP_TZ: kind = set_value(c, duckdb_create_timestamp_tz(AT(duckdb_timestamp))); break;
    case DUCKDB_TYPE_TIMESTAMP_TZ_NS: kind = set_value(c, duckdb_create_timestamp_tz_ns(AT(duckdb_timestamp_ns))); break;
    case DUCKDB_TYPE_TIMESTAMP_S: kind = set_value(c, duckdb_create_timestamp_s(AT(duckdb_timestamp_s))); break;
    case DUCKDB_TYPE_TIMESTAMP_MS: kind = set_value(c, duckdb_create_timestamp_ms(AT(duckdb_timestamp_ms))); break;
    case DUCKDB_TYPE_TIMESTAMP_NS: kind = set_value(c, duckdb_create_timestamp_ns(AT(duckdb_timestamp_ns))); break;
    case DUCKDB_TYPE_INTERVAL: kind = set_value(c, duckdb_create_interval(AT(duckdb_interval))); break;
    case DUCKDB_TYPE_UUID: {
        /* stored as a signed hugeint with the top bit flipped, so that it sorts correctly */
        duckdb_hugeint v = AT(duckdb_hugeint);
        duckdb_uhugeint u = { v.lower, (uint64_t)v.upper ^ (UINT64_C(1) << 63) };
        kind = set_value(c, duckdb_create_uuid(u));
        break;
    }
    case DUCKDB_TYPE_DECIMAL: kind = set_decimal(c, type, data, r); break;
    case DUCKDB_TYPE_ENUM: kind = set_enum(c, type, data, r); break;
    default: break;
    }
    duckdb_destroy_logical_type(&type);
    return kind;
}

int64_t czk_cell_int(uint64_t h) { return CALL(h)->cell_int; }
double czk_cell_real(uint64_t h) { return CALL(h)->cell_real; }
size_t czk_cell_len(uint64_t h) { return CALL(h)->cell_len; }
size_t czk_cell_copy(uint64_t h, uint8_t *out, size_t cap) {
    czk_call *c = CALL(h);
    return copy_out(c->cell_ptr, c->cell_len, out, cap);
}

void czk_free(uint64_t h) {
    czk_call *c = CALL(h);
    stop_timing(c);
    if (c->cell_owned) duckdb_free(c->cell_owned);
    if (c->chunk) duckdb_destroy_data_chunk(&c->chunk);
    if (c->has_result) duckdb_destroy_result(&c->result);
    if (c->stmt) duckdb_destroy_prepare(&c->stmt);
    if (c->append_tx && !c->finished) {
        /* Rows may already have been flushed into the transaction, so it cannot commit. */
        pthread_mutex_lock(&c->db->lock);
        if (c->db->tx == c->append_tx) c->db->poisoned = 1;
        pthread_mutex_unlock(&c->db->lock);
    }
    if (c->appender) {
        duckdb_appender_clear(c->appender); /* destroying would otherwise write buffered rows */
        duckdb_appender_destroy(&c->appender);
    }
    free(c->err);
    free(c);
}
