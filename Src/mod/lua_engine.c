/*
 * lua_engine.c — Lua 脚本引擎实现
 *
 * 每线程一个 lua_State（TLS），完全无锁，IOCP 多线程全并行。
 * 每个 worker 线程首次调用 Lua 时自动创建独立 VM 并加载脚本。
 * 脚本通过 server.* API 注册路由和中间件，C 侧通过 registry table 查找调用。
 */

#include "lua_engine.h"
#include "lua_db.h"
#include "router.h"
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

/* ================================================================
 * 热重载：世代计数器
 *
 * lua_engine_reload() 只做一件事：原子递增 g_generation。
 * 每个工作线程拥有一个 LuaSlot（存于 TLS），其中记录
 * 自己的 lua_State 和建立时的世代号。
 * lua_engine_get() 居头比较世代：
 *   - 相同：直接返回旧 VM（快速路径，无锁）。
 *   - 不同：关闭旧 VM，重新加载脚本，应用新世代号。
 * 正在执行中的请求会跳过 get()，全程使用旧 VM，不受任何影响。
 * ================================================================ */
static volatile LONG g_generation = 0;

typedef struct {
    lua_State *L;
    LONG       gen;   /* 建立时的世代号 */
} LuaSlot;

/* 考证所有 LuaSlot，供 lua_engine_free 统一清理 */
#define MAX_LUA_STATES 128
static LuaSlot      *g_all_slots[MAX_LUA_STATES];
static volatile LONG  g_slot_count = 0;
static CRITICAL_SECTION g_slot_cs;

/* 仅保护日志输出，避免多线程 printf 交错 */
static CRITICAL_SECTION g_log_cs;

/* lightuserdata keys（地址唯一，用作 registry key） */
static const char REG_KEY_ROUTES    = 'R';
static const char REG_KEY_BEFORE_MW = 'B';
static const char REG_KEY_AFTER_MW  = 'A';

/* ================================================================
 * server.store — 全局线程安全 KV 存储
 * 所有 per-thread lua_State 共享此 hashmap，通过 SRWLOCK 保护。
 * ================================================================ */
static SRWLOCK      g_store_lock;
static hashmap_t   *g_store_map = NULL;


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

    /* route_params（路径参数捕获，如 :id / *wildcard） */
    lua_newtable(L);
    if (req->route_params)
        hm_foreach(req->route_params, hm_to_lua_cb, L);
    lua_setfield(L, -2, "route_params");

    /* 异步 DB 查询所需的连接上下文 */
    lua_pushinteger(L, (lua_Integer)req->conn_id);
    lua_setfield(L, -2, "conn_id");
    lua_pushinteger(L, (lua_Integer)req->after_write);
    lua_setfield(L, -2, "after_write");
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
 * server.store C 函数实现
 * ================================================================ */

/* store.set(key, value) */
static int l_store_set(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    const char *val = luaL_checkstring(L, 2);
    char *k = _strdup(key);
    char *v = _strdup(val);
    if (!k || !v) { free(k); free(v); return 0; }

    AcquireSRWLockExclusive(&g_store_lock);
    char *old_val = (char *)hm_get(g_store_map, k);
    bool is_new   = hm_set(g_store_map, k, v);
    if (!is_new) {
        free(k);              /* map 保留旧 key，新 k 未用 */
        if (old_val) free(old_val);  /* 替换掉的旧 value */
    }
    ReleaseSRWLockExclusive(&g_store_lock);
    return 0;
}

/* store.get(key) → string | nil */
static int l_store_get(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    AcquireSRWLockShared(&g_store_lock);
    const char *val = (const char *)hm_get(g_store_map, key);
    if (val) lua_pushstring(L, val);  /* pushstring 内部复制，释放锁安全 */
    else     lua_pushnil(L);
    ReleaseSRWLockShared(&g_store_lock);
    return 1;
}

/* store.del(key) → boolean (true=deleted, false=not found) */
static int l_store_del(lua_State *L)
{
    const char *key = luaL_checkstring(L, 1);
    AcquireSRWLockExclusive(&g_store_lock);
    char *old_val = (char *)hm_get(g_store_map, key);
    if (old_val) {
        hm_del(g_store_map, key);
        free(old_val);   /* slot 中的 key 指针随 del 丢失，小量泄漏可接受 */
    }
    ReleaseSRWLockExclusive(&g_store_lock);
    lua_pushboolean(L, old_val != NULL);
    return 1;
}

/* store.incr(key [, delta=1]) → new_integer_value
 * 读-改-写在写锁内完成，保证原子性。 */
static int l_store_incr(lua_State *L)
{
    const char *key   = luaL_checkstring(L, 1);
    lua_Integer delta = luaL_optinteger(L, 2, 1);
    char *k = _strdup(key);
    if (!k) { lua_pushinteger(L, 0); return 1; }

    AcquireSRWLockExclusive(&g_store_lock);
    char *old_val = (char *)hm_get(g_store_map, k);
    long long cur = old_val ? atoll(old_val) : 0LL;
    cur += (long long)delta;
    char num_buf[32];
    snprintf(num_buf, sizeof(num_buf), "%lld", cur);
    char *v = _strdup(num_buf);
    if (v) {
        bool is_new = hm_set(g_store_map, k, v);
        if (!is_new) {
            free(k);
            if (old_val) free(old_val);
        }
    } else {
        free(k);
    }
    ReleaseSRWLockExclusive(&g_store_lock);
    lua_pushinteger(L, (lua_Integer)cur);
    return 1;
}

typedef struct {
    lua_State  *L;
    const char *prefix;
    size_t      plen;
    int         count;
} store_keys_ctx_t;

static bool store_keys_cb(const void *key, void *value, void *udata)
{
    (void)value;
    store_keys_ctx_t *ctx = (store_keys_ctx_t *)udata;
    const char *k = (const char *)key;
    if (ctx->plen == 0 || strncmp(k, ctx->prefix, ctx->plen) == 0) {
        lua_pushstring(ctx->L, k);
        lua_rawseti(ctx->L, -2, ++ctx->count);
    }
    return true;
}

/* store.keys([prefix]) → table of matching key strings */
static int l_store_keys(lua_State *L)
{
    const char *prefix = luaL_optstring(L, 1, "");
    lua_newtable(L);
    AcquireSRWLockShared(&g_store_lock);
    store_keys_ctx_t ctx = { L, prefix, strlen(prefix), 0 };
    hm_foreach(g_store_map, store_keys_cb, &ctx);
    ReleaseSRWLockShared(&g_store_lock);
    return 1;
}

static bool store_free_entry_cb(const void *key, void *val, void *udata)
{
    (void)udata;
    free((void *)key);
    free(val);
    return true;
}

static const luaL_Reg store_lib[] = {
    { "set",  l_store_set  },
    { "get",  l_store_get  },
    { "del",  l_store_del  },
    { "incr", l_store_incr },
    { "keys", l_store_keys },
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

    /* 注册 server.* 函数，并挂载 server.store 子表 */
    luaL_newlib(L, server_lib);
    luaL_newlib(L, store_lib);
    lua_setfield(L, -2, "store");
    lua_setglobal(L, "server");

    /* 注册 db.* 库 */
    lua_db_register(L);

    /* 加载脚本 */
    if (g_script_dir[0]) load_scripts(L, g_script_dir);

    EnterCriticalSection(&g_log_cs);
    printf("[Lua] VM created for thread %lu (gen=%ld)\n",
           GetCurrentThreadId(), (long)g_generation);
    LeaveCriticalSection(&g_log_cs);

    return L;
}

/* 获取当前线程的 lua_State
 * 歓迎堅向：比较世代号，不符则关闭旧 VM 并重建。 */
static lua_State *lua_engine_get(void)
{
    if (g_tls_index == TLS_OUT_OF_INDEXES) return NULL;

    LuaSlot *slot = (LuaSlot *)TlsGetValue(g_tls_index);
    LONG cur_gen  = g_generation;   /* volatile 读取 */

    if (slot) {
        if (slot->gen == cur_gen) {
            return slot->L;   /* 快速路径：同一世代，直接复用 */
        }
        /* 世代变化：关闭旧 VM，在原 slot 上重建 */
        if (slot->L) {
            lua_close(slot->L);
            slot->L = NULL;
        }
    } else {
        /* 线程第一次使用：分配 slot 并注册到全局表 */
        slot = (LuaSlot *)calloc(1, sizeof(LuaSlot));
        if (!slot) return NULL;
        TlsSetValue(g_tls_index, slot);

        EnterCriticalSection(&g_slot_cs);
        LONG idx = g_slot_count;
        if (idx < MAX_LUA_STATES) {
            g_all_slots[idx] = slot;
            g_slot_count++;
        }
        LeaveCriticalSection(&g_slot_cs);
    }

    slot->L   = create_lua_state();
    slot->gen = cur_gen;
    return slot->L;
}

/* lua_db.c 通过 extern 调用此函数获取当前线程的 lua_State */
void *lua_engine_get_state(void)
{
    return (void *)lua_engine_get();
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

    g_generation = 0;
    g_slot_count = 0;
    memset(g_all_slots, 0, sizeof(g_all_slots));

    InitializeCriticalSection(&g_log_cs);
    InitializeCriticalSection(&g_slot_cs);

    InitializeSRWLock(&g_store_lock);
    g_store_map = hm_new(hm_hash_str, hm_eq_str);

    printf("[SERVER: Info] Lua engine init (per-thread TLS + hot-reload, scripts: %s)\n",
           g_script_dir[0] ? g_script_dir : "(none)");
}


res_buf_t lua_route_dispatch(request_t *req)
{
    res_buf_t result = {NULL, 0};
    lua_State *L = lua_engine_get();
    if (!L) return result;

    lua_pushcfunction(L, lua_msgh);
    int errfunc = lua_gettop(L);

    lua_rawgetp(L, LUA_REGISTRYINDEX, &REG_KEY_ROUTES);
    int routes_idx = lua_gettop(L);

    /* 1. 先尝试精确匹配 "METHOD /path" */
    lua_pushfstring(L, "%s %s", req->method, req->path);
    lua_gettable(L, routes_idx);

    /* 2. 未找到再尝试通配 "* /path" */
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        lua_pushfstring(L, "* %s", req->path);
        lua_gettable(L, routes_idx);
    }

    /* 3. 模式路由：遍历所有包含 ':' 或 '*' 的路由尝试匹配 */
    if (!lua_isfunction(L, -1)) {
        lua_pop(L, 1);
        lua_pushnil(L);  /* lua_next 第一个 key */
        int found = 0;
        while (lua_next(L, routes_idx) != 0) {
            /* 栈： key 在 -2， value 在 -1 */
            if (lua_isstring(L, -2) && lua_isfunction(L, -1)) {
                const char *rkey = lua_tostring(L, -2);
                if (strchr(rkey, ':') || strchr(rkey, '*')) {
                    char kbuf[HTTP_METHOD_MAX + HTTP_URI_MAX + 2];
                    strncpy(kbuf, rkey, sizeof(kbuf) - 1);
                    kbuf[sizeof(kbuf) - 1] = '\0';
                    char *sp = strchr(kbuf, ' ');
                    if (sp) {
                        *sp = '\0';
                        const char *rmethod  = kbuf;
                        const char *rpattern = sp + 1;
                        if (strcmp(rmethod, "*") == 0 ||
                            strcmp(rmethod, req->method) == 0) {
                            if (router_pattern_match(rpattern, req->path, req)) {
                                /* 匹配：将函数移到栈顶，删除 key */
                                lua_remove(L, -2);
                                found = 1;
                                break;
                            }
                        }
                    }
                }
            }
            lua_pop(L, 1);  /* 弹出 value，保留 key 给 lua_next */
        }
        if (!found) lua_pushnil(L);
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

    /* 异步 DB 查询返回 "db_pending" 哨兵字符串 */
    if (lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "db_pending") == 0) {
        lua_pop(L, 3);  /* pop result + routes_tbl + msgh */
        return RES_DB_PENDING;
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


void lua_engine_reload(void)
{
    LONG new_gen = InterlockedIncrement(&g_generation);
    EnterCriticalSection(&g_log_cs);
    printf("[Lua] Reload scheduled (gen=%ld) "
           "\u2014 each worker rebuilds VM on next request\n", (long)new_gen);
    LeaveCriticalSection(&g_log_cs);
}


void lua_engine_free(void)
{
    /* 关闭所有线程创建的 lua_State */
    EnterCriticalSection(&g_slot_cs);
    LONG count = g_slot_count;
    if (count > MAX_LUA_STATES) count = MAX_LUA_STATES;
    for (LONG i = 0; i < count; i++) {
        if (g_all_slots[i]) {
            if (g_all_slots[i]->L) {
                lua_close(g_all_slots[i]->L);
                g_all_slots[i]->L = NULL;
            }
            free(g_all_slots[i]);
            g_all_slots[i] = NULL;
        }
    }
    g_slot_count = 0;
    LeaveCriticalSection(&g_slot_cs);

    if (g_tls_index != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls_index);
        g_tls_index = TLS_OUT_OF_INDEXES;
    }

    DeleteCriticalSection(&g_log_cs);
    DeleteCriticalSection(&g_slot_cs);

    /* 释放共享 store */
    if (g_store_map) {
        hm_foreach(g_store_map, store_free_entry_cb, NULL);
        hm_free(g_store_map);
        g_store_map = NULL;
    }

    printf("[Lua] Engine freed (%ld VMs closed).\n", (long)count);
}
