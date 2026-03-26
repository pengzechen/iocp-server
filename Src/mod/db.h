/*
 * db.h — 异步数据库查询框架
 *
 * 核心设计：
 *   1. view 函数提交 DB 查询后返回 DB_PENDING 哨兵值，dispatch_http 不发响应
 *   2. DB 线程池中阻塞执行 SQL，完成后 PostQueuedCompletionStatus 通知 IOCP
 *   3. IOCP 工作线程通过 conn_id 查找连接，调用回调发送响应
 *
 * 可扩展性：db_backend_t 接口可适配 SQLite / MySQL / Redis 等后端
 */

#ifndef __DB_INCLUDE__
#define __DB_INCLUDE__

#include <windows.h>
#include <stdint.h>
#include "response.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 连接句柄以 void* 传递，避免与 main2.c 循环依赖 */
typedef void *db_conn_handle_t;

/* ================================================================
 * DB 查询结果
 * ================================================================ */

/* 单行数据：列名数组 + 值数组 */
typedef struct {
    int          ncols;      /* 列数 */
    char       **col_names;  /* 列名数组 [ncols]，由 db 模块分配 */
    char       **col_values; /* 值数组   [ncols]，由 db 模块分配 */
} db_row_t;

/* 查询结果集 */
typedef struct {
    int          ok;         /* 1=成功, 0=失败 */
    char        *errmsg;     /* 错误信息（失败时），由 db 模块分配 */
    int          nrows;      /* 结果行数 */
    int          ncols;      /* 列数 */
    char       **col_names;  /* 列名 [ncols] */
    db_row_t    *rows;       /* 行数据 [nrows] */
    int          affected;   /* INSERT/UPDATE/DELETE 影响的行数 */
} db_result_t;

/* 释放查询结果 */
void db_result_free(db_result_t *r);

/* ================================================================
 * 异步回调类型
 * ================================================================ */

/*
 * DB 查询完成后的回调函数。
 * 在 IOCP 工作线程上下文中执行（线程安全，无竞态）。
 *
 * 参数：
 *   conn_handle — 连接句柄（PER_HANDLE_DATA*），可能为 NULL（连接已断开）
 *   after_write — keep-alive 信息
 *   result      — 查询结果，回调内用完后框架自动释放
 *   user_data   — 用户自定义数据（回调内需要 free）
 */
typedef void (*db_callback_fn)(db_conn_handle_t conn_handle,
                               int after_write,
                               db_result_t *result,
                               void *user_data);

/* ================================================================
 * IOCP 集成常量
 * ================================================================ */
#define DB_COMPLETION_KEY  0xDB000000UL   /* PostQueuedCompletionStatus 的 CompletionKey */

/*
 * 异步 DB 哨兵值：view 返回此值表示"响应尚未就绪，等 DB 回调"。
 * dispatch_http 检测到后不发送响应、不释放连接。
 */
#define RES_DB_PENDING  ((res_buf_t){ (char *)(uintptr_t)1, 0 })

/* DB 完成上下文（通过 PostQueuedCompletionStatus 投递到 IOCP） */
typedef struct {
    OVERLAPPED      ov;           /* 必须是第一个成员 */
    ULONG           conn_id;      /* 连接 ID（弱引用，不持有指针） */
    int             after_write;  /* keep-alive 信息 */
    db_result_t     result;       /* 查询结果 */
    db_callback_fn  callback;     /* 完成回调 */
    void           *user_data;    /* 回调自定义数据 */
} db_completion_t;

/* ================================================================
 * 连接映射表（conn_id → PER_HANDLE_DATA*）
 * ================================================================ */

/* 初始化连接映射表 */
void db_conn_map_init(void);

/* 生成下一个唯一连接 ID（原子操作，线程安全） */
ULONG db_conn_id_next(void);

/* 注册连接（在 handle_alloc 之后调用） */
void db_conn_map_register(ULONG conn_id, void *phd);

/* 注销连接（在 close_client 释放资源之前调用） */
void db_conn_map_unregister(ULONG conn_id);

/* 查找连接（返回 PER_HANDLE_DATA* 或 NULL） */
void *db_conn_map_lookup(ULONG conn_id);

/* ================================================================
 * 公共接口
 * ================================================================ */

/*
 * 初始化 DB 模块。
 *   db_path   — SQLite 数据库文件路径（如 "./data.db"）
 *   pool_min  — 线程池最小线程数
 *   pool_max  — 线程池最大线程数
 *   hCompPort — IOCP 完成端口句柄
 *
 * 返回 0 成功，-1 失败。
 */
int db_init(const char *db_path, int pool_min, int pool_max, HANDLE hCompPort);

/*
 * 关闭 DB 模块，释放所有资源。
 */
void db_shutdown(void);

/*
 * 提交异步 SQL 查询（无参数）。
 *
 *   conn_id     — 当前连接 ID
 *   after_write — keep-alive 信息（AFTER_WRITE_READ 或 AFTER_WRITE_CLOSE）
 *   sql         — SQL 语句
 *   callback    — 查询完成后的回调
 *   user_data   — 传递给回调的自定义数据（可为 NULL）
 *
 * 调用后立即返回，SQL 在独立线程中执行。
 */
void db_async_query(ULONG conn_id, int after_write,
                    const char *sql,
                    db_callback_fn callback, void *user_data);

/*
 * 提交异步参数化 SQL 查询（防注入）。
 *
 *   conn_id     — 当前连接 ID
 *   after_write — keep-alive 信息
 *   sql         — 带 ? 占位符的 SQL 语句
 *   params      — 参数字符串数组（绑定到 ?1, ?2, ...）
 *   nparams     — 参数个数
 *   callback    — 查询完成后的回调
 *   user_data   — 传递给回调的自定义数据（可为 NULL）
 *
 * 调用后立即返回，SQL 在独立线程中执行。
 */
void db_async_query_params(ULONG conn_id, int after_write,
                           const char *sql,
                           const char **params, int nparams,
                           db_callback_fn callback, void *user_data);

/*
 * 同步执行 SQL（在当前线程阻塞，用于初始化建表等场景）。
 * 返回结果需要调用 db_result_free() 释放。
 */
db_result_t db_sync_query(const char *sql);

/*
 * 同步执行无结果 SQL（CREATE TABLE / INSERT 等）。
 * 返回 0 成功，-1 失败。
 */
int db_sync_exec(const char *sql);

#ifdef __cplusplus
}
#endif

#endif /* __DB_INCLUDE__ */
