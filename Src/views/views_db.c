/*
 * views_db.c — 异步数据库测试视图
 *
 * 路由：
 *   GET  /db/init    — 创建测试表（同步）
 *   GET  /db/users   — 异步查询所有用户，返回 JSON
 *   GET  /db/insert?name=xxx&email=xxx — 异步插入用户
 */

#include "views.h"
#include "../mod/db.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* ================================================================
 * /db/init — 同步创建测试表
 * ================================================================ */
res_buf_t view_db_init(const request_t *req)
{
    (void)req;
    const char *sql =
        "CREATE TABLE IF NOT EXISTS users ("
        "  id    INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  name  TEXT NOT NULL,"
        "  email TEXT DEFAULT ''"
        ");";

    int rc = db_sync_exec(sql);
    if (rc == 0) {
        const char *json = "{\"status\":\"ok\",\"message\":\"table users created\"}";
        response_t res;
        res_init(&res);
        res_set_head(&res, "200 OK");
        res_set_type(&res, "application/json; charset=utf-8");
        res_set_body(&res, (char *)json, (unsigned int)strlen(json));
        return res_build(&res);
    } else {
        const char *json = "{\"status\":\"error\",\"message\":\"create table failed\"}";
        response_t res;
        res_init(&res);
        res_set_head(&res, "500 Internal Server Error");
        res_set_type(&res, "application/json; charset=utf-8");
        res_set_body(&res, (char *)json, (unsigned int)strlen(json));
        return res_build(&res);
    }
}

/* ================================================================
 * /db/users — 异步查询用户列表
 * ================================================================ */

/* DB 完成回调：将查询结果构建为 JSON 并发送 */
static void on_users_query_done(db_conn_handle_t conn_handle,
                                int after_write,
                                db_result_t *result,
                                void *user_data)
{
    (void)user_data;

    /* conn_handle 实际上是 PER_HANDLE_DATA*，
     * 但在 db.h 中声明为 void* 以避免循环依赖。
     * 我们需要把响应发出去——通过 extern 声明调用 start_async_write。 */

    char body[8192];
    int off = 0;

    if (!result->ok) {
        off = snprintf(body, sizeof(body),
                       "{\"status\":\"error\",\"message\":\"%s\"}",
                       result->errmsg ? result->errmsg : "unknown");
    } else {
        off += snprintf(body + off, sizeof(body) - (size_t)off,
                        "{\"status\":\"ok\",\"count\":%d,\"rows\":[", result->nrows);
        for (int i = 0; i < result->nrows; i++) {
            if (i > 0) body[off++] = ',';
            off += snprintf(body + off, sizeof(body) - (size_t)off, "{");
            for (int j = 0; j < result->rows[i].ncols; j++) {
                if (j > 0) body[off++] = ',';
                off += snprintf(body + off, sizeof(body) - (size_t)off,
                                "\"%s\":\"%s\"",
                                result->rows[i].col_names[j],
                                result->rows[i].col_values[j]);
            }
            off += snprintf(body + off, sizeof(body) - (size_t)off, "}");
        }
        off += snprintf(body + off, sizeof(body) - (size_t)off, "]}");
    }

    response_t res;
    res_init(&res);
    res_set_head(&res, "200 OK");
    res_set_type(&res, "application/json; charset=utf-8");
    res_set_body(&res, body, (unsigned int)off);
    res_buf_t buf = res_build(&res);

    /* 调用 main2.c 中导出的发送函数 */
    extern void db_send_response(void *phd, int after, const char *data, int len);
    db_send_response(conn_handle, after_write, buf.data, (int)buf.size);
    free(buf.data);
}

res_buf_t view_db_users(const request_t *req)
{
    db_async_query(req->conn_id, req->after_write,
                   "SELECT id, name, email FROM users ORDER BY id DESC LIMIT 100",
                   on_users_query_done, NULL);
    return RES_DB_PENDING;
}

/* ================================================================
 * /db/insert — 异步插入用户
 * ================================================================ */

static void on_insert_done(db_conn_handle_t conn_handle,
                           int after_write,
                           db_result_t *result,
                           void *user_data)
{
    (void)user_data;

    char body[512];
    int off;
    if (!result->ok) {
        off = snprintf(body, sizeof(body),
                       "{\"status\":\"error\",\"message\":\"%s\"}",
                       result->errmsg ? result->errmsg : "unknown");
    } else {
        off = snprintf(body, sizeof(body),
                       "{\"status\":\"ok\",\"affected\":%d}", result->affected);
    }

    response_t res;
    res_init(&res);
    res_set_head(&res, "200 OK");
    res_set_type(&res, "application/json; charset=utf-8");
    res_set_body(&res, body, (unsigned int)off);
    res_buf_t buf = res_build(&res);

    extern void db_send_response(void *phd, int after, const char *data, int len);
    db_send_response(conn_handle, after_write, buf.data, (int)buf.size);
    free(buf.data);
}

res_buf_t view_db_insert(const request_t *req)
{
    char name[256]  = {0};
    char email[256] = {0};
    req_get_query(req, "name",  name);
    req_get_query(req, "email", email);

    if (name[0] == '\0') {
        const char *json = "{\"status\":\"error\",\"message\":\"name is required\"}";
        response_t res;
        res_init(&res);
        res_set_head(&res, "400 Bad Request");
        res_set_type(&res, "application/json; charset=utf-8");
        res_set_body(&res, (char *)json, (unsigned int)strlen(json));
        return res_build(&res);
    }

    /* 参数化查询防止 SQL 注入 */
    const char *params[] = { name, email };
    db_async_query_params(req->conn_id, req->after_write,
                          "INSERT INTO users (name, email) VALUES (?, ?)",
                          params, 2,
                          on_insert_done, NULL);
    return RES_DB_PENDING;
}

/* ================================================================
 * /db — 测试首页（HTML 页面）
 * ================================================================ */
res_buf_t view_db_page(const request_t *req)
{
    (void)req;
    const char *html =
        "<html><head><title>Async DB Test</title></head>"
        "<body>"
        "<h1>Async DB Test (SQLite + IOCP)</h1>"
        "<h2>API:</h2>"
        "<ul>"
        "<li><a href=\"/db/init\">/db/init</a> — Create test table</li>"
        "<li><a href=\"/db/users\">/db/users</a> — List all users (async)</li>"
        "<li><a href=\"/db/insert?name=Alice&email=alice@test.com\">"
            "/db/insert?name=Alice&amp;email=alice@test.com</a> — Insert (async)</li>"
        "<li><a href=\"/db/insert?name=Bob&email=bob@test.com\">"
            "/db/insert?name=Bob&amp;email=bob@test.com</a> — Insert Bob</li>"
        "</ul>"
        "<h2>Test Steps:</h2>"
        "<ol>"
        "<li>Click /db/init to create the table</li>"
        "<li>Click insert links to add users</li>"
        "<li>Click /db/users to see all users</li>"
        "</ol>"
        "</body></html>";
    return res_build_200(html);
}
