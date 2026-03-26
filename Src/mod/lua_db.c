/*
 * lua_db.c — Lua 侧数据库绑定实现
 *
 * Lua API:
 *   db.exec(sql)                              — 同步执行无结果 SQL（建表等）
 *   db.query(sql)                             — 同步查询，返回结果表
 *   db.async_query(req, sql, callback_name)   — 异步查询，回调全局函数
 *   db.async_query_params(req, sql, params, callback_name)
 *
 * 异步回调机制：
 *   Lua 回调通过全局函数名标识。DB 完成后在 IOCP 线程的 lua_State 中
 *   查找该全局函数并调用，传入 result 表。回调返回 response 表，由 C 层
 *   转换并发送 HTTP 响应。
 *
 * 兼容 per-thread Lua VM：每个线程加载相同脚本，全局函数在所有 VM 中均存在。
 */

#include "lua_db.h"
#include "db.h"
#include "response.h"

#include "../lib/lua-5.5.0/lua.h"
#include "../lib/lua-5.5.0/lauxlib.h"
#include "../lib/lua-5.5.0/lualib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 前向声明：lua_engine.c 中的函数 */
extern void *lua_engine_get_state(void);

/* 前向声明：main2.c 中的发送函数 */
extern void db_send_response(void *phd, int after, const char *data, int len);

/* ================================================================
 * Helper: db_result_t → Lua table
 *
 * 将 C 查询结果转为 Lua 表：
 * {
 *   ok       = true/false,
 *   errmsg   = "..." or nil,
 *   affected = N,
 *   rows = {
 *     { col1 = "val1", col2 = "val2" },
 *     ...
 *   }
 * }
 * ================================================================ */
static void push_db_result(lua_State *L, db_result_t *r)
{
    lua_createtable(L, 0, 4);

    lua_pushboolean(L, r->ok);
    lua_setfield(L, -2, "ok");

    if (r->errmsg) {
        lua_pushstring(L, r->errmsg);
        lua_setfield(L, -2, "errmsg");
    }

    lua_pushinteger(L, r->affected);
    lua_setfield(L, -2, "affected");

    /* rows 数组 */
    lua_createtable(L, r->nrows, 0);
    for (int i = 0; i < r->nrows; i++) {
        db_row_t *row = &r->rows[i];
        lua_createtable(L, 0, row->ncols);
        for (int j = 0; j < row->ncols; j++) {
            lua_pushstring(L, row->col_values[j] ? row->col_values[j] : "");
            lua_setfield(L, -2, row->col_names[j] ? row->col_names[j] : "");
        }
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "rows");
}


/* ================================================================
 * db.exec(sql) → boolean, errmsg
 * ================================================================ */
static int l_db_exec(lua_State *L)
{
    const char *sql = luaL_checkstring(L, 1);
    int rc = db_sync_exec(sql);
    lua_pushboolean(L, rc == 0);
    if (rc != 0)
        lua_pushliteral(L, "exec failed");
    else
        lua_pushnil(L);
    return 2;
}


/* ================================================================
 * db.query(sql) → result_table
 * ================================================================ */
static int l_db_query(lua_State *L)
{
    const char *sql = luaL_checkstring(L, 1);
    db_result_t r = db_sync_query(sql);
    push_db_result(L, &r);
    db_result_free(&r);
    return 1;
}


/* ================================================================
 * 异步上下文（通过 user_data 传递给 DB 回调）
 * ================================================================ */
typedef struct {
    char callback_name[256];   /* Lua 全局函数名 */
} lua_db_async_ctx_t;


/* ================================================================
 * DB 异步完成回调（C 侧）
 *
 * 在 IOCP 工作线程中执行，获取当前线程的 lua_State，
 * 查找全局回调函数并调用。
 * ================================================================ */
void lua_db_on_complete(void *conn_handle, int after_write,
                        db_result_t *result, void *user_data)
{
    lua_db_async_ctx_t *ctx = (lua_db_async_ctx_t *)user_data;
    db_result_t *db_result  = result;

    lua_State *L = (lua_State *)lua_engine_get_state();
    if (!L) {
        fprintf(stderr, "[lua_db] No lua_State for IOCP thread\n");
        free(ctx);
        return;
    }

    /* 查找全局回调函数 */
    lua_getglobal(L, ctx->callback_name);
    if (!lua_isfunction(L, -1)) {
        fprintf(stderr, "[lua_db] Callback '%s' not found\n", ctx->callback_name);
        lua_pop(L, 1);
        free(ctx);
        return;
    }

    /* 压入 result 表 */
    push_db_result(L, db_result);

    /* pcall(callback, result) → response_table */
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        fprintf(stderr, "[lua_db] Callback error: %s\n", lua_tostring(L, -1));
        lua_pop(L, 1);
        free(ctx);
        return;
    }

    /* 将 Lua 返回值转为 HTTP 响应 */
    res_buf_t buf = {NULL, 0};

    if (lua_isstring(L, -1)) {
        /* 字符串简写 → 200 text/html */
        size_t body_len = 0;
        const char *body = lua_tolstring(L, -1, &body_len);
        response_t res;
        res_init(&res);
        res_set_head(&res, "200 OK");
        res_set_type(&res, "text/html; charset=utf-8");
        res_set_body(&res, (char *)body, (unsigned int)body_len);
        buf = res_build(&res);
    } else if (lua_istable(L, -1)) {
        /* table: { status, content_type, body } */
        int status = 200;
        lua_getfield(L, -1, "status");
        if (lua_isinteger(L, -1)) status = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);

        const char *ct = "text/html; charset=utf-8";
        lua_getfield(L, -1, "content_type");
        if (lua_isstring(L, -1)) ct = lua_tostring(L, -1);

        size_t body_len = 0;
        const char *body = "";
        lua_getfield(L, -2, "body");
        if (lua_isstring(L, -1)) body = lua_tolstring(L, -1, &body_len);

        response_t res;
        res_init(&res);
        char head_code[64];
        snprintf(head_code, sizeof(head_code), "%d %s",
                 status,
                 status == 200 ? "OK" :
                 status == 400 ? "Bad Request" :
                 status == 500 ? "Internal Server Error" : "OK");
        res_set_head(&res, head_code);
        res_set_type(&res, ct);
        res_set_body(&res, (char *)body, (unsigned int)body_len);
        buf = res_build(&res);

        lua_pop(L, 2); /* pop content_type + body */
    }

    lua_pop(L, 1); /* pop return value */

    if (buf.data && conn_handle) {
        db_send_response(conn_handle, after_write, buf.data, (int)buf.size);
        free(buf.data);
    } else {
        free(buf.data);
    }

    free(ctx);
}


/* ================================================================
 * db.async_query(req, sql, callback_name)
 *
 * req:           request 表（含 conn_id, after_write）
 * sql:           SQL 语句
 * callback_name: 全局函数名（字符串）
 * ================================================================ */
static int l_db_async_query(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *sql           = luaL_checkstring(L, 2);
    const char *callback_name = luaL_checkstring(L, 3);

    /* 从 req 表中读取 conn_id 和 after_write */
    lua_getfield(L, 1, "conn_id");
    ULONG conn_id = (ULONG)luaL_checkinteger(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "after_write");
    int after_write = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);

    /* 构建异步上下文 */
    lua_db_async_ctx_t *ctx = (lua_db_async_ctx_t *)calloc(1, sizeof(lua_db_async_ctx_t));
    if (!ctx) return 0;
    strncpy(ctx->callback_name, callback_name, sizeof(ctx->callback_name) - 1);

    db_async_query(conn_id, after_write, sql,
                   (db_callback_fn)lua_db_on_complete, ctx);
    return 0;
}


/* ================================================================
 * db.async_query_params(req, sql, params_table, callback_name)
 *
 * params_table: Lua 数组 {"value1", "value2", ...}
 * ================================================================ */
static int l_db_async_query_params(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TTABLE);
    const char *sql = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TTABLE);
    const char *callback_name = luaL_checkstring(L, 4);

    /* 从 req 表中读取 conn_id 和 after_write */
    lua_getfield(L, 1, "conn_id");
    ULONG conn_id = (ULONG)luaL_checkinteger(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, 1, "after_write");
    int after_write = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);

    /* 读取参数数组 */
    int nparams = (int)luaL_len(L, 3);
    const char **params = NULL;
    if (nparams > 0) {
        params = (const char **)calloc((size_t)nparams, sizeof(char *));
        if (!params) return 0;
        for (int i = 1; i <= nparams; i++) {
            lua_rawgeti(L, 3, i);
            params[i - 1] = lua_tostring(L, -1);  /* 生命周期在此函数内安全 */
            lua_pop(L, 1);
        }
    }

    /* 构建异步上下文 */
    lua_db_async_ctx_t *ctx = (lua_db_async_ctx_t *)calloc(1, sizeof(lua_db_async_ctx_t));
    if (!ctx) { free(params); return 0; }
    strncpy(ctx->callback_name, callback_name, sizeof(ctx->callback_name) - 1);

    db_async_query_params(conn_id, after_write, sql,
                          params, nparams,
                          (db_callback_fn)lua_db_on_complete, ctx);

    free(params);  /* db_async_query_params 内部已深拷贝 */
    return 0;
}


/* ================================================================
 * 注册 db.* 表到 lua_State
 * ================================================================ */
static const luaL_Reg db_lib[] = {
    { "exec",               l_db_exec },
    { "query",              l_db_query },
    { "async_query",        l_db_async_query },
    { "async_query_params", l_db_async_query_params },
    { NULL, NULL }
};

void lua_db_register(lua_State *L)
{
    luaL_newlib(L, db_lib);
    lua_setglobal(L, "db");
}
