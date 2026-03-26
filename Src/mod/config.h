#ifndef __SERVER_CONFIG_H__
#define __SERVER_CONFIG_H__

/* ================================================================
 * server_config_t — 服务器运行时配置
 *
 * 使用方式：
 *   1. 在 main() 最开始调用 config_load(&g_cfg, path)
 *      path 为 NULL 时自动在可执行文件同级目录查找 config.lua；
 *      若文件不存在则自动生成一份默认配置后加载。
 *   2. config_dump(&g_cfg) 在启动时打印当前配置
 * ================================================================ */

typedef struct {
    /* 网络 */
    int  port;                 /* 监听端口，默认 8080 */
    int  accept_pool_size;     /* 预投递 AcceptEx 数量，默认 16，上限 32 */

    /* IOCP / 线程 */
    int  iocp_threads;         /* 工作线程数，0 = auto (CPU×2)，默认 0 */
    int  conn_pool_size;       /* 连接对象池大小，默认 4096 */

    /* 请求限制 */
    int  max_body_size;        /* POST body 最大字节数，默认 16 MB */

    /* 优雅关机 */
    int  drain_timeout_sec;    /* 等待活跃连接自然结束的最长秒数，默认 30 */

    /* 路径 */
    char www_root[256];        /* 静态文件根目录，默认 ./www */
    char scripts_dir[256];     /* Lua 脚本目录，默认 ./scripts */

    /* 静态文件缓存 */
    int  static_scan_interval; /* 目录扫描间隔（秒），默认 10 */
    int  static_cache_mb;      /* 内存缓存上限（MB），默认 50 */

    /* 日志 */
    char log_file[256];        /* 日志文件路径，默认 server.log */
    int  log_level;            /* 最低记录级别：0=info 1=debug 2=warn 3=error */
    int  log_max_mb;           /* 日志文件最大大小（MB），默认 10 */

    /* 数据库 */
    char db_path[256];         /* SQLite 数据库文件路径，默认 ./data.db */
    int  db_pool_min;          /* DB 线程池最小线程数，默认 2 */
    int  db_pool_max;          /* DB 线程池最大线程数，默认 8 */
} server_config_t;


/*
 * 从指定路径加载 Lua 配置文件到 cfg。
 *   path  — 配置文件路径；传 NULL 时在可执行文件同级目录自动定位。
 *           若文件不存在，自动生成带注释的默认 config.lua 后再加载。
 * 若文件有语法错误，打印警告并使用内置默认值。
 */
void config_load(server_config_t *cfg, const char *path);

/*
 * 将默认配置模板写入指定路径（若文件已存在则跳过）。
 * 返回 0 成功，-1 失败。
 */
int config_write_default(const char *path);

/* 将当前配置打印到 stdout，在 main() 中调用一次 */
void config_dump(const server_config_t *cfg);

#endif /* __SERVER_CONFIG_H__ */
