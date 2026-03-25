/*
 * static_file 模块
 *
 * 提供静态文件服务，带内存缓存和后台目录扫描。
 *
 * 架构：
 *   - 索引表（hashmap）：uri_path → sf_entry_t
 *   - 后台扫描线程：每隔 N 秒递归扫描根目录，新增/删除/更新条目
 *   - SRWLOCK：读多写少，请求线程读锁、扫描线程写锁
 *   - 小文件（< SF_SMALL_THRESHOLD）：预加载到内存，请求时零磁盘 I/O
 *   - 大文件（>= SF_SMALL_THRESHOLD）：仅存元数据，请求时按需打开句柄
 *
 * 缓存策略扩展点：
 *   sf_entry_t 内含 access_count / last_access 字段，
 *   以及 list_node_t lru_node 用于未来 LRU 淘汰链。
 *   可通过 sf_set_cache_limit() 设置内存上限，触发淘汰。
 *
 * 不包含任何网络 I/O。
 */

#ifndef __STATIC_FILE_INCLUDE__
#define __STATIC_FILE_INCLUDE__

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

/* 小文件 / 大文件阈值：2MB */
#define SF_SMALL_THRESHOLD  (2 * 1024 * 1024)

/* 默认扫描间隔（秒） */
#define SF_SCAN_INTERVAL_DEFAULT 10

/* 默认缓存内存上限（字节），0 = 不限 */
#define SF_CACHE_LIMIT_DEFAULT   (1024*1024*50)  /* 50MB */


/* ---- 对调用者可见的服务结果（与旧版兼容） ---- */

typedef struct {
    bool    found;          /* 文件存在且可安全服务 */
    bool    is_large;       /* true = 大文件，需流式发送 */
    bool    is_gzip;        /* true = body 已 gzip 压缩 */
    bool    not_modified;   /* true = ETag 匹配，应返回 304 */
    char   *header;         /* HTTP 响应头（malloc，调用者负责 free） */
    int     header_len;
    char   *body;           /* 小文件：文件内容副本（malloc），大文件：NULL */
    int     body_len;
    HANDLE  hFile;          /* 大文件：已打开的文件句柄；小文件：INVALID_HANDLE_VALUE */
    DWORD   file_size;      /* 文件总大小 */
} sf_result_t;


#ifdef __cplusplus
extern "C" {
#endif

/*
 * 初始化静态文件模块。
 *   root_dir    — 静态文件根目录
 *   scan_interval — 后台扫描间隔（秒），0 = 使用默认值
 */
void sf_init(const char *root_dir, int scan_interval);

/* 设置缓存内存上限（字节）。超限时淘汰访问最少的小文件缓存。0 = 不限。 */
void sf_set_cache_limit(uint64_t max_bytes);

/*
 * 根据 URI 路径提供文件。
 *   accept_gzip    —— 非零时尝试返回 gzip 压缩的小文件
 *   if_none_match  —— 请求头 If-None-Match 字符串，空字符串或 NULL 表示忽略
 *   - 缓存命中 + 小文件 → 从内存返回副本，零磁盘 I/O
 *   - 缓存命中 + 大文件 → 按需 CreateFile 打开句柄
 *   - 缓存未命中 → found=false
 *   - ETag 匹配 → not_modified=true，header 内含 304 响应
 */
sf_result_t sf_serve(const char *uri_path, int keep_alive, int accept_gzip,
                     const char *if_none_match);

/* 释放 sf_result_t 中的资源（header、body、hFile） */
void sf_result_free(sf_result_t *r);

/* 关闭后台扫描线程并释放索引 */
void sf_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* __STATIC_FILE_INCLUDE__ */
