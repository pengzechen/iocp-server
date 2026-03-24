/*
 * lua_engine.c — Lua 脚本引擎实现
 *
 * 每线程一个 lua_State（TLS），完全无锁，IOCP 多线程全并行。
 * 每个 worker 线程首次调用 Lua 时自动创建独立 VM 并加载脚本。
 * 脚本通过 server.* API 注册路由和中间件，C 侧通过 registry table 查找调用。
 */

#include "lua_engine.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "../lib/lua-5.5.0/lua.h"
#include "../lib/lua-5.5.0/lauxlib.h"
#include "../lib/lua-5.5.0/lualib.h"

#include "../lib/hashmap/hashmap.h"

/* ================================================================
 * 全局状态（只读，初始化后不再修改）
 * ================================================================ */

static DWORD  g_tls_index = TLS_OUT_OF_INDEXES;
static char   g_script_dir[512] = {0};

/* 跟踪所有创建的 lua_State，用于 lua_engine_free 统一关闭 */
#define MAX_LUA_STATES 128
static lua_State   *g_all_states[MAX_LUA_STATES];
static volatile LONG g_state_count = 0;

/* 仅保护日志输出，避免多线程 printf 交错 */
static CRITICAL_SECTION g_log_cs;

/* lightuserdata keys（地址唯一，用作 registry key） */
static const char REG_KEY_ROUTES    = 'R';
static const char REG_KEY_BEFORE_MW = 'B';
static const char REG_KEY_AFTER_MW  = 'A';


/* ================================================================
 * 错误处理：带 traceback 的 pcall 错误函数
 * ================================================================ */

static int lua_msgh(lua_State *L)
{
    const char *msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg, 1);
    return 1;
}


/* ================================================================
 * Helper: request_t → Lua table
 * ================================================================ */

/* hashmap 遍历回调：将 k/v 压入栈顶 table */
static bool hm_to_lua_cb(const void *key, void *value, void *udata)
{
    lua_State *L = (lua_State *)udata;
    lua_pushstring(L, (const char *)key);
    lua_pushstring(L, (const char *)value);
    lua_settable(L, -3);
    return true;
}

static void push_request_table(lua_State *L, const request_t *req)
{
    lua_createtable(L, 0, 8);

    lua_pushstring(L, req->method);
    lua_setfield(L, -2, "method");

    lua_pushstring(L, req->path);
    lua_setfield(L, -2, "path");

    lua_pushstring(L, req->protocol);
    lua_setfield(L, -2, "protocol");

    lua_pushstring(L, req->version);
    lua_setfield(L, -2, "version");

    /* query */
    lua_newtable(L);
    if (req->query)
        hm_foreach(req->query, hm_to_lua_cb, L);
    lua_setfield(L, -2, "query");

    /* headers */
    lua_newtable(L);
    if (req->params)
        hm_foreach(req->params, hm_to_lua_cb, L);
    lua_setfield(L, -2, "headers");

    /* body */
    if (req->body.body && req->body.length > 0)
        lua_pushlstring(L, req->body.body, (size_t)req->body.length);
    else
        lua_pushliteral(L, "");
    lua_setfield(L, -2, "body");
}


/* ================================================================
 * Helper: Lua return table → res_buf_t
 *
 * 支持两种返回形式：
 *   1. table: { status=200, content_type="...", body="..." }
 *   2. string: 等价于 { status=200, body=字符串 }
 * ================================================================ */

static const char *status_to_text(int code)
{
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 500: return "Internal Server Error";
        default:  return "OK";
    }
}

static res_buf_t lua_result_to_response(lua_State *L, int idx)
{
    res_buf_t result = {NULL, 0};

    /* 字符串简写：等价于 200 + text/html */
    if (lua_isstring(L, idx)) {
        size_t body_len = 0;
        const char *body = lua_tolstring(L, idx, &body_len);
        response_t res;
        res_init(&res);
        res_set_head(&res, "200 OK");
        res_set_type(&res, "text/html; charset=utf-8");
        res_set_body(&res, (char *)body, (unsigned int)body_len);
        result = res_build(&res);
        return result;
    }

    if (!lua_istable(L, idx)) return result;

    /* status */
    int status = 200;
    lua_getfield(L, idx, "status");
    if (lua_isinteger(L, -1)) status = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);

    /* content_type */
    lua_getfield(L, idx, "content_type");
    const char *ct = "text/html; charset=utf-8";
    if (lua_isstring(L, -1)) ct = lua_tostring(L, -1);

    response_t res;
    res_init(&res);
    char head_code[64];
    snprintf(head_code, sizeof(head_code), "%d %s", status, status_to_text(status));
    res_set_head(&res, head_code);
    res_set_type(&res, ct);
    lua_pop(L, 1);  /* pop content_type */

    /* headers (optional table) */
    lua_getfield(L, idx, "headers");
    if (lua_istable(L, -1)) {
        /* TODO: 未来可在此遍历自定义 header */
    }
    lua_pop(L, 1);

    /* body */
    size_t body_len = 0;
    const char *body = "";
    lua_getfield(L, idx, "body");
    if (lua_isstring(L, -1)) body = lua_tolstring(L, -1, &body_len);

    res_set_body(&res, (char *)body, (unsigned int)body_len);
    result = res_build(&res);
    lua_pop(L, 1);  /* pop body */

    return result;
}


/* ================================================================
 * C functions exposed to Lua as "server.*"
 * ================================================================ */

/*
 * server.route(method, path, handler_fn)
 *   method: "GET"/"POST"/"PUT"/"DELETE"/"*"(通配)
 *   path:   "/hello"
 *   handler_fn: function(req) → response_table | string
 */
static int l_server_route(lua_State *L)
{
    const char *method = luaL_checkstring(L, 1);
    const char *path   = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_ROUTES);
    lua_pushfstring(L, "%s %s", method, path);
    lua_pushvalue(L, 3);
    lua_settable(L, -3);
    lua_pop(L, 1);

    return 0;
}

/* server.use(handler_fn) — 全局 before 中间件 */
static int l_server_use(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_BEFORE_MW);
    int len = (int)luaL_len(L, -1);

    lua_createtable(L, 0, 2);
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "fn");
    /* prefix = nil → 全局 */

    lua_rawseti(L, -2, len + 1);
    lua_pop(L, 1);

    return 0;
}

/* server.use_path(prefix, handler_fn) — 前缀 before 中间件 */
static int l_server_use_path(lua_State *L)
{
    const char *prefix = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_BEFORE_MW);
    int len = (int)luaL_len(L, -1);

    lua_createtable(L, 0, 2);
    lua_pushvalue(L, 2);
    lua_setfield(L, -2, "fn");
    lua_pushstring(L, prefix);
    lua_setfield(L, -2, "prefix");

    lua_rawseti(L, -2, len + 1);
    lua_pop(L, 1);

    return 0;
}

/* server.use_after(handler_fn) — 全局 after 中间件 */
static int l_server_use_after(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_AFTER_MW);
    int len = (int)luaL_len(L, -1);

    lua_createtable(L, 0, 2);
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "fn");

    lua_rawseti(L, -2, len + 1);
    lua_pop(L, 1);

    return 0;
}

/* server.use_after_path(prefix, handler_fn) */
static int l_server_use_after_path(lua_State *L)
{
    const char *prefix = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_AFTER_MW);
    int len = (int)luaL_len(L, -1);

    lua_createtable(L, 0, 2);
    lua_pushvalue(L, 2);
    lua_setfield(L, -2, "fn");
    lua_pushstring(L, prefix);
    lua_setfield(L, -2, "prefix");

    lua_rawseti(L, -2, len + 1);
    lua_pop(L, 1);

    return 0;
}

static const luaL_Reg server_lib[] = {
    { "route",          l_server_route },
    { "use",            l_server_use },
    { "use_path",       l_server_use_path },
    { "use_after",      l_server_use_after },
    { "use_after_path", l_server_use_after_path },
    { NULL, NULL }
};


/* ================================================================
 * 沙箱：移除危险的全局函数
 * ================================================================ */

static void sandbox_lua(lua_State *L)
{
    lua_pushnil(L); lua_setglobal(L, "os");
    lua_pushnil(L); lua_setglobal(L, "io");
    lua_pushnil(L); lua_setglobal(L, "loadfile");
    lua_pushnil(L); lua_setglobal(L, "dofile");

    /* 限制 C 模块加载 */
    luaL_dostring(L, "package.cpath = ''");
}


/* ================================================================
 * 加载脚本目录下所有 .lua 文件
 * ================================================================ */

static void load_scripts(lua_State *L, const char *dir)
{
    char pattern[512];
    snprintf(pattern, sizeof(pattern), "%s\\*.lua", dir);

    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        printf("[Lua] No scripts found in %s\n", dir);
        return;
    }

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        char filepath[512];
        snprintf(filepath, sizeof(filepath), "%s/%s", dir, fd.cFileName);

        lua_pushcfunction(L, lua_msgh);
        int errfunc = lua_gettop(L);

        if (luaL_loadfile(L, filepath) != LUA_OK) {
            EnterCriticalSection(&g_log_cs);
            fprintf(stderr, "[Lua] Loading: %s ... LOAD ERROR: %s\n",
                    filepath, lua_tostring(L, -1));
            LeaveCriticalSection(&g_log_cs);
            lua_pop(L, 2);
            continue;
        }

        if (lua_pcall(L, 0, 0, errfunc) != LUA_OK) {
            EnterCriticalSection(&g_log_cs);
            fprintf(stderr, "[Lua] Loading: %s ... RUN ERROR: %s\n",
                    filepath, lua_tostring(L, -1));
            LeaveCriticalSection(&g_log_cs);
            lua_pop(L, 2);
            continue;
        }

        lua_pop(L, 1);  /* pop msgh */

        EnterCriticalSection(&g_log_cs);
        printf("[Lua] Loading: %s ... OK\n", filepath);
        LeaveCriticalSection(&g_log_cs);

    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
}


/* ================================================================
 * 路径前缀匹配（与 C middleware.c 逻辑一致）
 * ================================================================ */

static bool lua_prefix_match(lua_State *L, int entry_idx, const char *path)
{
    lua_getfield(L, entry_idx, "prefix");
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return true;   /* nil = 全局 */
    }
    const char *prefix = lua_tostring(L, -1);
    size_t plen = strlen(prefix);
    bool match = false;
    if (strncmp(path, prefix, plen) == 0) {
        char c = path[plen];
        match = (c == '\0' || c == '/' || c == '?');
    }
    lua_pop(L, 1);
    return match;
}


/* ================================================================
 * 每线程 lua_State 创建（TLS 延迟初始化）
 * ================================================================ */

static lua_State *create_lua_state(void)
{
    lua_State *L = luaL_newstate();
    if (!L) {
        fprintf(stderr, "[Lua] Failed to create Lua state for thread %lu!\n",
                GetCurrentThreadId());
        return NULL;
    }

    luaL_openlibs(L);
    sandbox_lua(L);

    /* 设置 package.path */
    if (g_script_dir[0]) {
        char lua_code[600];
        snprintf(lua_code, sizeof(lua_code),
                 "package.path = '%s/?.lua;%s/?/init.lua'",
                 g_script_dir, g_script_dir);
        luaL_dostring(L, lua_code);
    }

    /* 创建 registry 内部表 */
    lua_newtable(L);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &REG_KEY_ROUTES);
    lua_newtable(L);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &REG_KEY_BEFORE_MW);
    lua_newtable(L);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &REG_KEY_AFTER_MW);

    /* 注册 server.* 函数 */
    luaL_newlib(L, server_lib);
    lua_setglobal(L, "server");

    /* 加载脚本 */
    if (g_script_dir[0]) load_scripts(L, g_script_dir);

    /* 记录到全局数组，供 lua_engine_free 统一关闭 */
    LONG idx = InterlockedIncrement(&g_state_count) - 1;
    if (idx < MAX_LUA_STATES) {
        g_all_states[idx] = L;
    }

    EnterCriticalSection(&g_log_cs);
    printf("[Lua] VM created for thread %lu (total: %ld)\n",
           GetCurrentThreadId(), idx + 1);
    LeaveCriticalSection(&g_log_cs);

    return L;
}

/* 获取当前线程的 lua_State（延迟创建） */
static lua_State *lua_engine_get(void)
{
    if (g_tls_index == TLS_OUT_OF_INDEXES) return NULL;

    lua_State *L = (lua_State *)TlsGetValue(g_tls_index);
    if (!L) {
        L = create_lua_state();
        if (L) TlsSetValue(g_tls_index, L);
    }
    return L;
}


/* ================================================================
 * 公开 API 实现
 * ================================================================ */

void lua_engine_init(const char *script_dir)
{
    g_tls_index = TlsAlloc();
    if (g_tls_index == TLS_OUT_OF_INDEXES) {
        fprintf(stderr, "[Lua] TlsAlloc failed!\n");
        return;
    }

    if (script_dir) {
        strncpy(g_script_dir, script_dir, sizeof(g_script_dir) - 1);
        g_script_dir[sizeof(g_script_dir) - 1] = '\0';
    }

    g_state_count = 0;
    memset(g_all_states, 0, sizeof(g_all_states));

    InitializeCriticalSection(&g_log_cs);

    printf("[SERVER: Info] Lua engine init (per-thread TLS mode, scripts: %s)\n",
           g_script_dir[0] ? g_script_dir : "(none)");
}


res_buf_t lua_route_dispatch(const request_t *req)
{
    res_buf_t result = {NULL, 0};
    lua_State *L = lua_engine_get();
    if (!L) return result;

    lua_pushcfunction(L, lua_msgh);
    int errfunc = lua_gettop(L);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_ROUTES);

    /* 先尝试精确匹配 "GET /path" */
    lua_pushfstring(L, "%s %s", req->method, req->path);
    lua_gettable(L, -2);

    /* 未找到再尝试通配 "* /path" */
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        lua_pushfstring(L, "* %s", req->path);
        lua_gettable(L, -2);
    }

    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 3);   /* pop nil + routes_tbl + msgh */
        return result;
    }

    push_request_table(L, req);
    if (lua_pcall(L, 1, 1, errfunc) != LUA_OK) {
        fprintf(stderr, "[Lua] Route error: %s\n", lua_tostring(L, -1));
        lua_pop(L, 1);

        response_t res;
        res_init(&res);
        res_set_head(&res, "500 Internal Server Error");
        res_set_type(&res, "text/plain");
        const char *body = "500 - Lua Script Error";
        res_set_body(&res, (char *)body, (unsigned int)strlen(body));
        result = res_build(&res);

        lua_pop(L, 2);  /* pop routes_tbl + msgh */
        return result;
    }

    result = lua_result_to_response(L, -1);
    lua_pop(L, 3);  /* pop result + routes_tbl + msgh */

    return result;
}


bool lua_mw_run_before(const request_t *req, res_buf_t *out)
{
    lua_State *L = lua_engine_get();
    if (!L) return false;

    lua_pushcfunction(L, lua_msgh);
    int errfunc = lua_gettop(L);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_BEFORE_MW);
    int len = (int)luaL_len(L, -1);

    for (int i = 1; i <= len; i++) {
        lua_rawgeti(L, -1, i);

        if (!lua_prefix_match(L, lua_gettop(L), req->path)) {
            lua_pop(L, 1);
            continue;
        }

        lua_getfield(L, -1, "fn");
        push_request_table(L, req);
        if (lua_pcall(L, 1, 1, errfunc) != LUA_OK) {
            fprintf(stderr, "[Lua] Before-MW error: %s\n", lua_tostring(L, -1));
            lua_pop(L, 2);
            continue;
        }

        if (lua_istable(L, -1)) {
            *out = lua_result_to_response(L, -1);
            if (out->data) {
                lua_pop(L, 4);  /* pop result + entry + mw_tbl + msgh */
                return true;
            }
        } else if (lua_isstring(L, -1)) {
            const char *s = lua_tostring(L, -1);
            if (strcmp(s, "next") != 0) {
                *out = lua_result_to_response(L, -1);
                if (out->data) {
                    lua_pop(L, 4);
                    return true;
                }
            }
        }
        lua_pop(L, 2);  /* pop result + entry */
    }

    lua_pop(L, 2);  /* pop mw_tbl + msgh */
    return false;
}


void lua_mw_run_after(const request_t *req, res_buf_t *res)
{
    lua_State *L = lua_engine_get();
    if (!L) return;

    lua_pushcfunction(L, lua_msgh);
    int errfunc = lua_gettop(L);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_AFTER_MW);
    int len = (int)luaL_len(L, -1);

    for (int i = 1; i <= len; i++) {
        lua_rawgeti(L, -1, i);

        if (!lua_prefix_match(L, lua_gettop(L), req->path)) {
            lua_pop(L, 1);
            continue;
        }

        lua_getfield(L, -1, "fn");
        push_request_table(L, req);
        if (res->data && res->size > 0)
            lua_pushlstring(L, res->data, res->size);
        else
            lua_pushliteral(L, "");

        if (lua_pcall(L, 2, 1, errfunc) != LUA_OK) {
            fprintf(stderr, "[Lua] After-MW error: %s\n", lua_tostring(L, -1));
            lua_pop(L, 2);
            continue;
        }

        if (lua_isstring(L, -1)) {
            size_t new_len = 0;
            const char *new_data = lua_tolstring(L, -1, &new_len);
            char *copy = (char *)malloc(new_len + 1);
            if (copy) {
                memcpy(copy, new_data, new_len);
                copy[new_len] = '\0';
                free(res->data);
                res->data = copy;
                res->size = (unsigned int)new_len;
            }
        }
        lua_pop(L, 2);  /* pop result + entry */
    }

    lua_pop(L, 2);  /* pop mw_tbl + msgh */
}


void lua_engine_free(void)
{
    /* 关闭所有线程创建的 lua_State */
    LONG count = InterlockedCompareExchange(&g_state_count, 0, 0);
    if (count > MAX_LUA_STATES) count = MAX_LUA_STATES;
    for (LONG i = 0; i < count; i++) {
        if (g_all_states[i]) {
            lua_close(g_all_states[i]);
            g_all_states[i] = NULL;
        }
    }
    InterlockedExchange(&g_state_count, 0);

    if (g_tls_index != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls_index);
        g_tls_index = TLS_OUT_OF_INDEXES;
    }

    DeleteCriticalSection(&g_log_cs);

    printf("[Lua] Engine freed (%ld VMs closed).\n", (long)count);
}
