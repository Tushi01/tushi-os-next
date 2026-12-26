/* SQLite amalgamation test: real SQLite 3.50.4 (public
 * domain, fetched pinned by fetch.sh) compiled musl-static
 * with this harness. Creates/opens a database on TushiFS
 * ($HOME/sqlite-selftest.db), inserts and selects real rows,
 * checks integrity, proves fcntl byte-range locking via a
 * forked contender (SQLITE_BUSY), and detects a database
 * left by a previous boot (SQLITE-PERSIST-OK) so the boot
 * suite proves persistence across reboot on the same disk.
 * Success prints SQLITE-APP-OK, exit 52. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sqlite3.h"

static sqlite3 *db;

static void fail(const char *what)
{
    printf("SQLITE-FAIL %s: %s\n", what,
           db ? sqlite3_errmsg(db) : "no db");
    fflush(stdout);
    exit(1);
}

static void exec_sql(const char *sql)
{
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
        printf("SQLITE-FAIL exec %s: %s\n", sql, err);
        fflush(stdout);
        exit(1);
    }
}

/* Single integer result; *found=0 when no row. */
static long long query_int(const char *sql, int *found)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        fail("prepare");
    int rc = sqlite3_step(st);
    long long v = 0;
    *found = (rc == SQLITE_ROW);
    if (*found)
        v = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return v;
}

int main(void)
{
    const char *home = getenv("HOME");
    char path[256];
    snprintf(path, sizeof(path), "%s/sqlite-selftest.db",
             home ? home : "/home");
    printf("sqlite %s db=%s\n", sqlite3_libversion(), path);
    if (strcmp(sqlite3_libversion(), "3.50.4") != 0)
        fail("version");
    if (sqlite3_open(path, &db) != SQLITE_OK)
        fail("open");
    exec_sql("PRAGMA journal_mode=DELETE");
    exec_sql("PRAGMA synchronous=FULL");

    int found = 0;
    long long have = query_int(
        "SELECT count(*) FROM sqlite_master "
        "WHERE type='table' AND name='boots'", &found);
    long long boot;
    if (!found || have == 0) {
        exec_sql("CREATE TABLE boots(n INTEGER PRIMARY KEY)");
        exec_sql("CREATE TABLE items(id INTEGER PRIMARY KEY,"
                 " name TEXT, val INTEGER)");
        exec_sql("INSERT INTO boots VALUES(1)");
        boot = 1;
        printf("SQLITE-CREATE-OK\n");
    } else {
        boot = query_int("SELECT max(n) FROM boots", &found);
        if (!found || boot < 1)
            fail("persist boot row");
        long long cnt = query_int("SELECT count(*) FROM items",
                                  &found);
        long long sum = query_int("SELECT sum(val) FROM items",
                                  &found);
        if (cnt != 100 || sum != 5050)
            fail("persist items");
        printf("SQLITE-PERSIST-OK boot=%lld\n", boot);
        boot++;
        char sql[64];
        snprintf(sql, sizeof(sql),
                 "INSERT INTO boots VALUES(%lld)", boot);
        exec_sql(sql);
    }

    /* Rewrite the items table inside one transaction. */
    exec_sql("BEGIN");
    exec_sql("DELETE FROM items");
    sqlite3_stmt *ins = NULL;
    if (sqlite3_prepare_v2(db,
            "INSERT INTO items VALUES(?1, ?2, ?3)", -1, &ins,
            NULL) != SQLITE_OK)
        fail("prepare insert");
    for (int i = 1; i <= 100; i++) {
        char name[32];
        snprintf(name, sizeof(name), "item-%d", i);
        sqlite3_bind_int(ins, 1, i);
        sqlite3_bind_text(ins, 2, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 3, i);
        if (sqlite3_step(ins) != SQLITE_DONE)
            fail("insert step");
        sqlite3_reset(ins);
    }
    sqlite3_finalize(ins);
    exec_sql("COMMIT");

    long long cnt = query_int("SELECT count(*) FROM items",
                              &found);
    long long sum = query_int(
        "SELECT sum(val) FROM items WHERE val > 50", &found);
    if (cnt != 100 || sum != 3775)
        fail("select aggregate");

    /* integrity_check must report exactly "ok". */
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1,
                           &st, NULL) != SQLITE_OK)
        fail("prepare integrity");
    if (sqlite3_step(st) != SQLITE_ROW ||
        strcmp((const char *)sqlite3_column_text(st, 0),
               "ok") != 0)
        fail("integrity_check");
    sqlite3_finalize(st);
    printf("SQLITE-INTEGRITY-OK\n");

    /* Locking: hold an exclusive transaction; a forked child
     * opening the same database must get SQLITE_BUSY on
     * write (real fcntl F_SETLK byte-range locks). */
    exec_sql("BEGIN EXCLUSIVE");
    exec_sql("UPDATE boots SET n=n WHERE n=1");
    pid_t pid = fork();
    if (pid == 0) {
        sqlite3 *cdb = NULL;
        if (sqlite3_open(path, &cdb) != SQLITE_OK)
            _exit(2);
        sqlite3_busy_timeout(cdb, 0);
        char *err = NULL;
        int rc = sqlite3_exec(cdb,
            "INSERT INTO boots VALUES(9999)", NULL, NULL, &err);
        _exit(rc == SQLITE_BUSY ? 0 : 3);
    }
    if (pid < 0)
        fail("fork");
    int status = 0;
    if (waitpid(pid, &status, 0) != pid ||
        !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        fail("lock contender not BUSY");
    exec_sql("ROLLBACK");
    printf("SQLITE-LOCK-OK\n");

    /* Close + reopen: data survives within the boot too. */
    if (sqlite3_close(db) != SQLITE_OK)
        fail("close");
    db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK)
        fail("reopen");
    cnt = query_int("SELECT count(*) FROM items", &found);
    long long boots = query_int("SELECT count(*) FROM boots",
                                &found);
    if (cnt != 100 || boots != boot)
        fail("reopen counts");
    if (sqlite3_close(db) != SQLITE_OK)
        fail("final close");
    printf("SQLITE-APP-OK\n");
    fflush(stdout);
    return 52;
}
