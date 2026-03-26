/*
 * db.c — 异步数据库查询框架实现（SQLite 后端 + Windows 线程池 + IOCP 通知）
 */

#include "db.h"
#include "log.h"
#include "../lib/hashmap/hashmap.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SQLite amalgamation — 需要在项目中包含 sqlite3.c / sqlite3.h */
#include "../lib/sqlite3/sqlite3.h"

/* ================================================================
 * 全局状态
 * ================================================================ */

static sqlite3          *g_db          = NULL;   /* SQLite 连接（线程池共享） */
static CRITICAL_SECTION  g_db_cs;                /* 保护 SQLite 串行访问 */
static HANDLE            g_hCompPort   = NULL;   /* IOCP 完成端口 */

/* ================================================================
 * 连接映射表：conn_id → PER_HANDLE_DATA*
 *
 * 使用 hm_hash_ptr / hm_eq_ptr，key 为 (void*)(uintptr_t)conn_id
 * ================================================================ */
static CRITICAL_SECTION  g_conn_map_cs;
static hashmap_t        *g_conn_map = NULL;
static volatile LONG     g_conn_id_gen = 0;      /* 单调递增 ID 生成器 */

void db_conn_map_init(void)
{
    InitializeCriticalSectionAndSpinCount(&g_conn_map_cs, 400);
    g_conn_map = hm_new(hm_hash_ptr, hm_eq_ptr);
}

ULONG db_conn_id_next(void)
{
    return (ULONG)InterlockedIncrement(&g_conn_id_gen);
}

void db_conn_map_register(ULONG conn_id, void *phd)
{
    EnterCriticalSection(&g_conn_map_cs);
    hm_set(g_conn_map, (const void *)(uintptr_t)conn_id, phd);
    LeaveCriticalSection(&g_conn_map_cs);
}

void db_conn_map_unregister(ULONG conn_id)
{
    EnterCriticalSection(&g_conn_map_cs);
    hm_del(g_conn_map, (const void *)(uintptr_t)conn_id);
    LeaveCriticalSection(&g_conn_map_cs);
}

void *db_conn_map_lookup(ULONG conn_id)
{
    void *result;
    EnterCriticalSection(&g_conn_map_cs);
    result = hm_get(g_conn_map, (const void *)(uintptr_t)conn_id);
    LeaveCriticalSection(&g_conn_map_cs);
    return result;
}

/* ================================================================
 * SQLite 后端实现
 * ================================================================ */

/* 执行 SQL，返回结果（在临界区内调用） */
static db_result_t sqlite_exec_query(const char *sql)
{
    db_result_t res;
    memset(&res, 0, sizeof(res));

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        res.ok = 0;
        const char *err = sqlite3_errmsg(g_db);
        res.errmsg = err ? _strdup(err) : _strdup("unknown error");
        return res;
    }

    /* 收集列信息 */
    int ncols = sqlite3_column_count(stmt);
    res.ncols = ncols;

    /* 如果是 SELECT 类语句 */
    int cap = 16;
    int nrows = 0;
    db_row_t *rows = NULL;
    char **col_names = NULL;

    if (ncols > 0) {
        col_names = (char **)calloc((size_t)ncols, sizeof(char *));
        for (int i = 0; i < ncols; i++) {
            const char *name = sqlite3_column_name(stmt, i);
            col_names[i] = name ? _strdup(name) : _strdup("");
        }
        res.col_names = col_names;
        rows = (db_row_t *)calloc((size_t)cap, sizeof(db_row_t));
    }

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (nrows >= cap) {
            cap *= 2;
            rows = (db_row_t *)realloc(rows, (size_t)cap * sizeof(db_row_t));
        }
        db_row_t *row = &rows[nrows];
        row->ncols = ncols;
        row->col_names = col_names;   /* 共享列名指针 */
        row->col_values = (char **)calloc((size_t)ncols, sizeof(char *));
        for (int i = 0; i < ncols; i++) {
            const char *val = (const char *)sqlite3_column_text(stmt, i);
            row->col_values[i] = val ? _strdup(val) : _strdup("");
        }
        nrows++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        res.ok = 0;
        const char *err = sqlite3_errmsg(g_db);
        res.errmsg = err ? _strdup(err) : _strdup("step error");
    } else {
        res.ok = 1;
    }

    res.nrows = nrows;
    res.rows = rows;
    res.affected = sqlite3_changes(g_db);

    sqlite3_finalize(stmt);
    return res;
}

void db_result_free(db_result_t *r)
{
    if (!r) return;

    /* 释放列名（只在 col_names 指针中释放一次） */
    if (r->col_names) {
        for (int i = 0; i < r->ncols; i++)
            free(r->col_names[i]);
        free(r->col_names);
    }

    /* 释放每行的值 */
    for (int i = 0; i < r->nrows; i++) {
        if (r->rows[i].col_values) {
            for (int j = 0; j < r->rows[i].ncols; j++)
                free(r->rows[i].col_values[j]);
            free(r->rows[i].col_values);
        }
        /* col_names 是共享指针，不在这里 free */
    }
    free(r->rows);
    free(r->errmsg);
    memset(r, 0, sizeof(*r));
}

/* ================================================================
 * 线程池 work callback
 * ================================================================ */

/* 线程池中执行的工作函数 */
typedef struct {
    ULONG           conn_id;
    int             after_write;
    char           *sql;
    char          **params;     /* 绑定参数数组（可为 NULL） */
    int             nparams;    /* 参数个数 */
    db_callback_fn  callback;
    void           *user_data;
} db_work_item_t;

/* 参数化 SQL 执行（在临界区内调用） */
static db_result_t sqlite_exec_query_params(const char *sql,
                                            char **params, int nparams)
{
    db_result_t res;
    memset(&res, 0, sizeof(res));

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        res.ok = 0;
        const char *err = sqlite3_errmsg(g_db);
        res.errmsg = err ? _strdup(err) : _strdup("unknown error");
        return res;
    }

    /* 绑定参数 */
    for (int i = 0; i < nparams; i++) {
        if (params[i])
            sqlite3_bind_text(stmt, i + 1, params[i], -1, SQLITE_STATIC);
        else
            sqlite3_bind_null(stmt, i + 1);
    }

    /* 收集列信息 */
    int ncols = sqlite3_column_count(stmt);
    res.ncols = ncols;

    int cap = 16;
    int nrows = 0;
    db_row_t *rows = NULL;
    char **col_names = NULL;

    if (ncols > 0) {
        col_names = (char **)calloc((size_t)ncols, sizeof(char *));
        for (int i = 0; i < ncols; i++) {
            const char *name = sqlite3_column_name(stmt, i);
            col_names[i] = name ? _strdup(name) : _strdup("");
        }
        res.col_names = col_names;
        rows = (db_row_t *)calloc((size_t)cap, sizeof(db_row_t));
    }

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (nrows >= cap) {
            cap *= 2;
            rows = (db_row_t *)realloc(rows, (size_t)cap * sizeof(db_row_t));
        }
        db_row_t *row = &rows[nrows];
        row->ncols = ncols;
        row->col_names = col_names;
        row->col_values = (char **)calloc((size_t)ncols, sizeof(char *));
        for (int i = 0; i < ncols; i++) {
            const char *val = (const char *)sqlite3_column_text(stmt, i);
            row->col_values[i] = val ? _strdup(val) : _strdup("");
        }
        nrows++;
    }

    if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
        res.ok = 0;
        const char *err = sqlite3_errmsg(g_db);
        res.errmsg = err ? _strdup(err) : _strdup("step error");
    } else {
        res.ok = 1;
    }

    res.nrows = nrows;
    res.rows = rows;
    res.affected = sqlite3_changes(g_db);

    sqlite3_finalize(stmt);
    return res;
}

static void db_work_item_free(db_work_item_t *item)
{
    if (!item) return;
    free(item->sql);
    if (item->params) {
        for (int i = 0; i < item->nparams; i++)
            free(item->params[i]);
        free(item->params);
    }
    free(item);
}

static DWORD WINAPI db_work_callback(LPVOID ctx)
{
    db_work_item_t *item = (db_work_item_t *)ctx;

    /* 在临界区中执行 SQL（SQLite 同一连接不是线程安全的） */
    db_result_t result;
    EnterCriticalSection(&g_db_cs);
    if (item->params && item->nparams > 0)
        result = sqlite_exec_query_params(item->sql, item->params, item->nparams);
    else
        result = sqlite_exec_query(item->sql);
    LeaveCriticalSection(&g_db_cs);

    /* 构建完成上下文，投递给 IOCP */
    db_completion_t *done = (db_completion_t *)calloc(1, sizeof(db_completion_t));
    if (done) {
        done->conn_id     = item->conn_id;
        done->after_write = item->after_write;
        done->result      = result;
        done->callback    = item->callback;
        done->user_data   = item->user_data;

        PostQueuedCompletionStatus(g_hCompPort, 0,
                                   (ULONG_PTR)DB_COMPLETION_KEY,
                                   (LPOVERLAPPED)done);
    } else {
        /* 分配失败，只能丢弃结果 */
        db_result_free(&result);
        if (item->user_data) free(item->user_data);
    }

    db_work_item_free(item);
    return 0;
}

/* ================================================================
 * 公共接口实现
 * ================================================================ */

int db_init(const char *db_path, int pool_min, int pool_max, HANDLE hCompPort)
{
    (void)pool_min; (void)pool_max;   /* QueueUserWorkItem 使用系统线程池，不需要手动配置 */
    g_hCompPort = hCompPort;

    /* 初始化连接映射表 */
    db_conn_map_init();

    /* 初始化 SQLite */
    InitializeCriticalSectionAndSpinCount(&g_db_cs, 400);
    int rc = sqlite3_open(db_path, &g_db);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "[db] sqlite3_open failed: %s\n",
                sqlite3_errmsg(g_db));
        return -1;
    }

    /* WAL 模式：提高并发读性能 */
    sqlite3_exec(g_db, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    /* 启用外键约束 */
    sqlite3_exec(g_db, "PRAGMA foreign_keys=ON;", NULL, NULL, NULL);

    printf("[db] SQLite opened: %s\n", db_path);
    return 0;
}

void db_shutdown(void)
{
    if (g_db) {
        sqlite3_close(g_db);
        g_db = NULL;
        printf("[db] SQLite closed\n");
    }
    DeleteCriticalSection(&g_db_cs);
    DeleteCriticalSection(&g_conn_map_cs);

    if (g_conn_map) {
        hm_free(g_conn_map);
        g_conn_map = NULL;
    }
}

static int db_submit_work(db_work_item_t *item)
{
    if (QueueUserWorkItem(db_work_callback, item, WT_EXECUTEDEFAULT)) {
        return 0;
    }
    fprintf(stderr, "[db] QueueUserWorkItem failed\n");
    db_work_item_free(item);
    return -1;
}

void db_async_query(ULONG conn_id, int after_write,
                    const char *sql,
                    db_callback_fn callback, void *user_data)
{
    db_work_item_t *item = (db_work_item_t *)calloc(1, sizeof(db_work_item_t));
    if (!item) return;

    item->conn_id     = conn_id;
    item->after_write = after_write;
    item->sql         = _strdup(sql);
    item->callback    = callback;
    item->user_data   = user_data;

    db_submit_work(item);
}

void db_async_query_params(ULONG conn_id, int after_write,
                           const char *sql,
                           const char **params, int nparams,
                           db_callback_fn callback, void *user_data)
{
    db_work_item_t *item = (db_work_item_t *)calloc(1, sizeof(db_work_item_t));
    if (!item) return;

    item->conn_id     = conn_id;
    item->after_write = after_write;
    item->sql         = _strdup(sql);
    item->callback    = callback;
    item->user_data   = user_data;

    if (nparams > 0 && params) {
        item->nparams = nparams;
        item->params  = (char **)calloc((size_t)nparams, sizeof(char *));
        if (item->params) {
            for (int i = 0; i < nparams; i++)
                item->params[i] = params[i] ? _strdup(params[i]) : NULL;
        }
    }

    db_submit_work(item);
}

db_result_t db_sync_query(const char *sql)
{
    EnterCriticalSection(&g_db_cs);
    db_result_t r = sqlite_exec_query(sql);
    LeaveCriticalSection(&g_db_cs);
    return r;
}

int db_sync_exec(const char *sql)
{
    char *errmsg = NULL;
    EnterCriticalSection(&g_db_cs);
    int rc = sqlite3_exec(g_db, sql, NULL, NULL, &errmsg);
    LeaveCriticalSection(&g_db_cs);

    if (rc != SQLITE_OK) {
        fprintf(stderr, "[db] exec error: %s\n", errmsg ? errmsg : "unknown");
        sqlite3_free(errmsg);
        return -1;
    }
    return 0;
}
