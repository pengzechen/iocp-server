#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#  define cfg_strcasecmp _stricmp
#else
#  include <strings.h>
#  include <unistd.h>
#  define cfg_strcasecmp strcasecmp
#endif

/* Lua 头文件（通过 CMake target_include_directories 已加入搜索路径） */
#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"

/* 默认配置文件名称 */
#define CONFIG_FILENAME "config.lua"

/* 预投递 AcceptEx 数量的硬性上限（对应 main2.c 中的静态数组大小） */
#define ACCEPT_POOL_MAX 32

/* ================================================================
 * 内部工具
 * ================================================================ */

/* 从栈顶 table 中读取整数字段，若缺失或类型错误则保留 *out 默认值 */
static void get_int_field(lua_State *L, const char *key, int *out)
{
    lua_getfield(L, -1, key);
    if (lua_isinteger(L, -1))
        *out = (int)lua_tointeger(L, -1);
    else if (lua_isnumber(L, -1))
        *out = (int)lua_tonumber(L, -1);
    lua_pop(L, 1);
}

/* 从栈顶 table 中读取字符串字段，若缺失或类型错误则保留 out 默认值 */
static void get_str_field(lua_State *L, const char *key, char *out, int max)
{
    lua_getfield(L, -1, key);
    if (lua_isstring(L, -1)) {
        strncpy(out, lua_tostring(L, -1), (size_t)(max - 1));
        out[max - 1] = '\0';
    }
    lua_pop(L, 1);
}

/* "info" / "debug" / "warn" / "error" → 整数级别 */
static int parse_log_level(const char *s)
{
    if (cfg_strcasecmp(s, "debug") == 0) return 1;
    if (cfg_strcasecmp(s, "warn")  == 0) return 2;
    if (cfg_strcasecmp(s, "error") == 0) return 3;
    return 0; /* 默认 info */
}

/* 填充全部默认值 */
static void config_set_defaults(server_config_t *cfg)
{
    cfg->port              = 8080;
    cfg->accept_pool_size  = 16;
    cfg->iocp_threads      = 0;    /* 0 = auto */
    cfg->conn_pool_size    = 4096;
    cfg->max_body_size     = 16 * 1024 * 1024;
    cfg->drain_timeout_sec = 30;

    strncpy(cfg->www_root,    "./www",      sizeof(cfg->www_root)    - 1);
    strncpy(cfg->scripts_dir, "./scripts",  sizeof(cfg->scripts_dir) - 1);

    cfg->static_scan_interval = 10;
    cfg->static_cache_mb      = 50;

    strncpy(cfg->log_file, "server.log", sizeof(cfg->log_file) - 1);
    cfg->log_level  = 0;   /* info */
    cfg->log_max_mb = 10;

    strncpy(cfg->db_path, "./data.db", sizeof(cfg->db_path) - 1);
    cfg->db_pool_min = 2;
    cfg->db_pool_max = 8;
}

/* ================================================================
 * 平台辅助：获取可执行文件所在目录
 * ================================================================ */

/*
 * 将可执行文件所在目录（含末尾路径分隔符）写入 out。
 * 成功返回 0，失败返回 -1。
 */
static int get_exe_dir(char *out, int max)
{
#ifdef _WIN32
    char buf[1024];
    DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
    if (len == 0 || len >= (DWORD)sizeof(buf)) return -1;
    /* 找最后一个 '\\' 并截断 */
    char *sep = buf + len;
    while (sep > buf && *sep != '\\' && *sep != '/') sep--;
    if (sep == buf) return -1;
    *(sep + 1) = '\0';  /* 保留末尾分隔符 */
    strncpy(out, buf, (size_t)(max - 1));
    out[max - 1] = '\0';
    return 0;
#else
    /* POSIX: 读 /proc/self/exe 媞不到就用 argv[0] （此处简化处理） */
    ssize_t len = readlink("/proc/self/exe", out, (size_t)(max - 1));
    if (len <= 0) return -1;
    out[len] = '\0';
    char *sep = out + len;
    while (sep > out && *sep != '/') sep--;
    if (sep == out) return -1;
    *(sep + 1) = '\0';
    return 0;
#endif
}

/* ================================================================
 * 默认配置模板文本
 * ================================================================ */
static const char k_default_config[] =
"-- =============================================================\n"
"-- config.lua  (auto-generated, edit and restart to apply)\n"
"-- =============================================================\n"
"\n"
"-- network / IOCP\n"
"server = {\n"
"    port             = 8080,\n"
"    iocp_threads     = 0,             -- 0 = auto (CPU cores x 2)\n"
"    conn_pool_size   = 4096,\n"
"    accept_pool_size = 16,            -- max 32\n"
"    max_body_size    = 16 * 1024 * 1024,\n"
"    drain_timeout    = 30,            -- graceful-shutdown wait (sec)\n"
"    www_root         = \"./www\",\n"
"    scripts_dir      = \"./scripts\",\n"
"}\n"
"\n"
"-- logging\n"
"log = {\n"
"    file    = \"server.log\",\n"
"    level   = \"info\",   -- info / debug / warn / error\n"
"    max_mb  = 10,\n"
"}\n"
"\n"
"-- static-file cache\n"
"static = {\n"
"    scan_interval = 10,   -- background dir-scan interval (sec)\n"
"    cache_mb      = 50,   -- in-memory cache limit (MB), 0 = unlimited\n"
"}\n"
"\n"
"-- database (async query)\n"
"database = {\n"
"    path     = \"./data.db\",   -- SQLite database file\n"
"    pool_min = 2,              -- thread pool min threads\n"
"    pool_max = 8,              -- thread pool max threads\n"
"}\n";

/* ================================================================
 * 公共辅助：将默认模板写入文件
 * ================================================================ */
int config_write_default(const char *path)
{
    /* 文件已存在则不覆盖 */
    FILE *exist = fopen(path, "r");
    if (exist) { fclose(exist); return 0; }

    FILE *fp = fopen(path, "w");
    if (!fp) {
        fprintf(stderr, "[config] cannot create default config: %s\n", path);
        return -1;
    }
    fputs(k_default_config, fp);
    fclose(fp);
    printf("[config] generated default config: %s\n", path);
    return 0;
}

/* ================================================================
 * 公共接口
 * ================================================================ */

void config_load(server_config_t *cfg, const char *path)
{
    config_set_defaults(cfg);

    /* 确定实际加载路径 */
    char resolved[1024];
    if (path && *path) {
        strncpy(resolved, path, sizeof(resolved) - 1);
        resolved[sizeof(resolved) - 1] = '\0';
    } else {
        /* path 为 NULL：在可执行文件同目录下定位 config.lua */
        char dir[768] = "./";
        get_exe_dir(dir, (int)sizeof(dir));
        snprintf(resolved, sizeof(resolved), "%s%s", dir, CONFIG_FILENAME);
        /* 若文件不存在则自动生成默认模板 */
        config_write_default(resolved);
    }

    printf("[config] loading: %s\n", resolved);

    lua_State *L = luaL_newstate();
    if (!L) {
        fprintf(stderr, "[config] luaL_newstate failed, using defaults\n");
        return;
    }
    luaL_openlibs(L);

    if (luaL_dofile(L, resolved) != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        /* 文件不存在时静默使用默认值；其它错误才提示 */
        if (err &&
            strstr(err, "No such file") == NULL &&
            strstr(err, "cannot open")  == NULL)
        {
            fprintf(stderr, "[config] warning: %s\n", err);
        }
        lua_close(L);
        return;
    }

    /* ---- [server] ---- */
    lua_getglobal(L, "server");
    if (lua_istable(L, -1)) {
        get_int_field(L, "port",             &cfg->port);
        get_int_field(L, "iocp_threads",     &cfg->iocp_threads);
        get_int_field(L, "conn_pool_size",   &cfg->conn_pool_size);
        get_int_field(L, "accept_pool_size", &cfg->accept_pool_size);
        get_int_field(L, "max_body_size",    &cfg->max_body_size);
        get_int_field(L, "drain_timeout",    &cfg->drain_timeout_sec);
        get_str_field(L, "www_root",         cfg->www_root,    (int)sizeof(cfg->www_root));
        get_str_field(L, "scripts_dir",      cfg->scripts_dir, (int)sizeof(cfg->scripts_dir));
    }
    lua_pop(L, 1);

    /* ---- [log] ---- */
    lua_getglobal(L, "log");
    if (lua_istable(L, -1)) {
        get_str_field(L, "file",   cfg->log_file, (int)sizeof(cfg->log_file));
        get_int_field(L, "max_mb", &cfg->log_max_mb);
        /* level 是字符串，单独处理 */
        lua_getfield(L, -1, "level");
        if (lua_isstring(L, -1))
            cfg->log_level = parse_log_level(lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    /* ---- [static] ---- */
    lua_getglobal(L, "static");
    if (lua_istable(L, -1)) {
        get_int_field(L, "scan_interval", &cfg->static_scan_interval);
        get_int_field(L, "cache_mb",      &cfg->static_cache_mb);
    }
    lua_pop(L, 1);

    /* ---- [database] ---- */
    lua_getglobal(L, "database");
    if (lua_istable(L, -1)) {
        get_str_field(L, "path",     cfg->db_path, (int)sizeof(cfg->db_path));
        get_int_field(L, "pool_min", &cfg->db_pool_min);
        get_int_field(L, "pool_max", &cfg->db_pool_max);
    }
    lua_pop(L, 1);

    lua_close(L);

    /* 安全约束 */
    if (cfg->port < 1 || cfg->port > 65535)  cfg->port = 8080;
    if (cfg->accept_pool_size < 1)             cfg->accept_pool_size = 1;
    if (cfg->accept_pool_size > ACCEPT_POOL_MAX) cfg->accept_pool_size = ACCEPT_POOL_MAX;
    if (cfg->conn_pool_size   < 64)            cfg->conn_pool_size   = 64;
    if (cfg->iocp_threads     < 0)             cfg->iocp_threads     = 0;
    if (cfg->max_body_size    < 4096)          cfg->max_body_size    = 4096;
    if (cfg->drain_timeout_sec < 0)            cfg->drain_timeout_sec = 0;
    if (cfg->static_scan_interval < 1)         cfg->static_scan_interval = 1;
    if (cfg->static_cache_mb  < 0)             cfg->static_cache_mb  = 0;
    if (cfg->log_level < 0 || cfg->log_level > 3) cfg->log_level = 0;
    if (cfg->log_max_mb < 1)                   cfg->log_max_mb = 1;
    if (cfg->db_pool_min < 1)                  cfg->db_pool_min = 1;
    if (cfg->db_pool_max < cfg->db_pool_min)   cfg->db_pool_max = cfg->db_pool_min;
    if (cfg->db_pool_max > 64)                 cfg->db_pool_max = 64;
}

void config_dump(const server_config_t *cfg)
{
    static const char *level_names[] = {"info", "debug", "warn", "error"};
    printf("========== Server Configuration ==========\n");
    printf("  port              : %d\n",  cfg->port);
    if (cfg->iocp_threads == 0)
        printf("  iocp_threads      : auto (CPU x2)\n");
    else
        printf("  iocp_threads      : %d\n",  cfg->iocp_threads);
    printf("  conn_pool_size    : %d\n",  cfg->conn_pool_size);
    printf("  accept_pool_size  : %d\n",  cfg->accept_pool_size);
    printf("  max_body_size     : %d MB\n", cfg->max_body_size / (1024 * 1024));
    printf("  drain_timeout     : %d s\n",  cfg->drain_timeout_sec);
    printf("  www_root          : %s\n",  cfg->www_root);
    printf("  scripts_dir       : %s\n",  cfg->scripts_dir);
    printf("  log_file          : %s\n",  cfg->log_file);
    printf("  log_level         : %s\n",  level_names[cfg->log_level]);
    printf("  log_max_mb        : %d MB\n", cfg->log_max_mb);
    printf("  static_scan       : %d s\n",  cfg->static_scan_interval);
    printf("  static_cache      : %d MB\n", cfg->static_cache_mb);
    printf("  db_path           : %s\n",  cfg->db_path);
    printf("  db_pool           : %d-%d threads\n", cfg->db_pool_min, cfg->db_pool_max);
    printf("==========================================\n");
}
