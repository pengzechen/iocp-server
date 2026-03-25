/*
 * static_file.c — 静态文件服务实现（带索引缓存 + 后台扫描）
 *
 * 架构：
 *   hashmap 索引 (uri_path → sf_entry_t)
 *   + SRWLOCK (请求读锁 / 扫描写锁)
 *   + 后台扫描线程 (FindFirstFile/FindNextFile 递归)
 *
 * 缓存策略扩展：
 *   sf_entry_t 含 access_count / last_access / lru_prev / lru_next，
 *   当设置了 cache_limit 时，小文件缓存超限则淘汰（当前：访问最少策略；
 *   未来可改为 LRU 链表，结构已预留）。
 */

#include "static_file.h"
#include "gzip.h"
#include "../lib/hashmap/hashmap.h"
#include "../lib/string_view/string_view.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>


/* ==============================================================
 *  缓存条目
 * ============================================================== */

typedef struct sf_entry {
    char            uri[MAX_PATH];     /* URI 路径（也作 hashmap key） */
    char            disk_path[MAX_PATH]; /* 磁盘绝对路径 */
    const char     *mime;              /* MIME 类型（静态指针，不需 free） */
    DWORD           file_size;
    FILETIME        mtime;             /* 最后修改时间，用于变更检测 */
    bool            is_large;          /* >= SF_SMALL_THRESHOLD */

    /* 小文件缓存 */
    char           *cached_body;       /* malloc 的文件内容，大文件 = NULL */
    char           *cached_gz_body;    /* gzip 压缩副本（malloc），NULL=未建立 */
    int             cached_gz_len;     /* cached_gz_body 字节数 */

    /* 缓存策略字段（为 LRU 等算法预留） */
    volatile LONG   access_count;      /* 命中计数（InterlockedIncrement） */
    volatile LONG   last_access;       /* 最后访问 tick (GetTickCount, 32-bit) */
    struct sf_entry *lru_prev;         /* LRU 双向链表（预留） */
    struct sf_entry *lru_next;

    /* HTTP 缓存验证字段 */
    char            etag[48];          /* ETag 字符串，如 "01D7A8BC12345678-9ABC" */
    char            last_modified[64]; /* Last-Modified HTTP 日期字符串 */
} sf_entry_t;


/* ==============================================================
 *  全局状态
 * ============================================================== */

static char         g_root_dir[MAX_PATH] = {0};
static hashmap_t   *g_index    = NULL;   /* uri → sf_entry_t* */
static SRWLOCK      g_lock;              /* 读写锁 */
static HANDLE       g_scan_thread = NULL;
static volatile LONG g_running = 0;      /* 1=运行中, 0=请停止 */
static int          g_scan_interval = SF_SCAN_INTERVAL_DEFAULT;
static uint64_t     g_cache_limit   = SF_CACHE_LIMIT_DEFAULT;
static LONG64 g_cache_used = 0; /* 当前缓存总字节（仅扫描线程修改） */


/* ==============================================================
 *  MIME 类型检测（共享静态表）
 * ============================================================== */

typedef struct { const char *ext; const char *mime; } mime_entry_t;

static const mime_entry_t g_mimes[] = {
    { ".html",  "text/html; charset=utf-8" },
    { ".htm",   "text/html; charset=utf-8" },
    { ".css",   "text/css; charset=utf-8" },
    { ".js",    "application/javascript; charset=utf-8" },
    { ".json",  "application/json; charset=utf-8" },
    { ".xml",   "application/xml; charset=utf-8" },
    { ".txt",   "text/plain; charset=utf-8" },
    { ".csv",   "text/csv; charset=utf-8" },
    { ".png",   "image/png" },
    { ".jpg",   "image/jpeg" },
    { ".jpeg",  "image/jpeg" },
    { ".gif",   "image/gif" },
    { ".svg",   "image/svg+xml" },
    { ".ico",   "image/x-icon" },
    { ".webp",  "image/webp" },
    { ".bmp",   "image/bmp" },
    { ".pdf",   "application/pdf" },
    { ".zip",   "application/zip" },
    { ".gz",    "application/gzip" },
    { ".tar",   "application/x-tar" },
    { ".mp3",   "audio/mpeg" },
    { ".mp4",   "video/mp4" },
    { ".webm",  "video/webm" },
    { ".woff",  "font/woff" },
    { ".woff2", "font/woff2" },
    { ".ttf",   "font/ttf" },
    { ".otf",   "font/otf" },
    { ".wasm",  "application/wasm" },
    { NULL, NULL }
};

static const char *sf_mime_type(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    for (int i = 0; g_mimes[i].ext; i++)
        if (_stricmp(dot, g_mimes[i].ext) == 0)
            return g_mimes[i].mime;
    return "application/octet-stream";
}


/* ==============================================================
 *  HTTP 响应头构建
 * ============================================================== */

static char *sf_build_header(const char *mime, DWORD file_size, int *out_len,
                             int keep_alive, int is_gzip,
                             const char *etag, const char *last_modified)
{
    char buf[1024];
    time_t now = time(NULL);
    struct tm *gmt = gmtime(&now);
    char date[64];
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", gmt);

    int n = snprintf(buf, sizeof(buf),
        "HTTP/1.1 200 OK\r\n"
        "Server: IOCP-Server\r\n"
        "Date: %s\r\n"
        "Content-Type: %s\r\n"
        "%s"                           /* Content-Encoding (conditional) */
        "%s"                           /* Vary (conditional) */
        "Content-Length: %lu\r\n"
        // "Cache-Control: no-cache\r\n"
        "ETag: %s\r\n"
        "Last-Modified: %s\r\n"
        "Connection: %s\r\n"
        "\r\n",
        date, mime,
        is_gzip ? "Content-Encoding: gzip\r\n" : "",
        is_gzip ? "Vary: Accept-Encoding\r\n"  : "",
        (unsigned long)file_size,
        etag          ? etag          : "",
        last_modified ? last_modified : "",
        keep_alive ? "keep-alive" : "close");

    char *header = (char *)malloc(n);
    if (header) { memcpy(header, buf, n); *out_len = n; }
    return header;
}


/* ==============================================================
 *  路径安全检查
 * ============================================================== */

static bool sf_path_safe(const char *path)
{
    if (!path || path[0] != '/') return false;
    string_view sv = sv_from_cstr(path);
    if (sv_contains(sv, SV("..")))          return false;
    if (sv_find_char(sv, '\\') != SV_NPOS) return false;
    if (sv.len <= 1)                        return false;
    return true;
}


/* ==============================================================
 *  缓存条目管理
 * ============================================================== */

/* 从磁盘读取文件内容到 cached_body（小文件专用） */
static bool entry_load_body(sf_entry_t *e)
{
    if (e->is_large || e->cached_body) return true;

    HANDLE hf = CreateFileA(e->disk_path, GENERIC_READ, FILE_SHARE_READ,
                            NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;

    char *buf = (char *)malloc(e->file_size);
    if (!buf) { CloseHandle(hf); return false; }

    DWORD rd = 0;
    BOOL ok = ReadFile(hf, buf, e->file_size, &rd, NULL);
    CloseHandle(hf);

    if (!ok || rd != e->file_size) { free(buf); return false; }

    e->cached_body = buf;
    g_cache_used += (LONG64)e->file_size;
    return true;
}

/* 释放条目的缓存体（淘汰用） */
static void entry_evict_body(sf_entry_t *e)
{
    if (e->cached_body) {
        g_cache_used -= (LONG64)e->file_size;
        free(e->cached_body);
        e->cached_body = NULL;
    }
    if (e->cached_gz_body) {
        free(e->cached_gz_body);
        e->cached_gz_body = NULL;
        e->cached_gz_len  = 0;
    }
}

/* 释放整个条目 */
static void entry_free(sf_entry_t *e)
{
    if (!e) return;
    entry_evict_body(e);
    free(e);
}


/* ==============================================================
 *  缓存淘汰（扩展点）
 *
 *  当前策略：遍历找 access_count 最小的小文件条目，释放其 body。
 *  未来可替换为 LRU 链表（O(1) 淘汰），结构已预留 lru_prev/lru_next。
 * ============================================================== */

typedef struct {
    sf_entry_t *victim;
    LONG        min_access;
} evict_ctx_t;

static bool find_victim_cb(const void *key, void *value, void *udata)
{
    (void)key;
    sf_entry_t *e = (sf_entry_t *)value;
    evict_ctx_t *ctx = (evict_ctx_t *)udata;
    if (e->cached_body && e->access_count < ctx->min_access) {
        ctx->min_access = e->access_count;
        ctx->victim = e;
    }
    return true;
}

/* 淘汰缓存直到低于限制。调用者须持有写锁。 */
static void sf_evict_if_needed(void)
{
    if (g_cache_limit == 0) return;

    while ((uint64_t)g_cache_used > g_cache_limit) {
        evict_ctx_t ctx = { NULL, LONG_MAX };
        hm_foreach(g_index, find_victim_cb, &ctx);
        if (!ctx.victim) break;   /* 无可淘汰 */
        entry_evict_body(ctx.victim);
        /* 条目保留（元数据），下次访问时按需重新加载 */
    }
}


/* ==============================================================
 *  FILETIME 比较
 * ============================================================== */

static bool filetime_eq(const FILETIME *a, const FILETIME *b)
{
    return a->dwHighDateTime == b->dwHighDateTime
        && a->dwLowDateTime  == b->dwLowDateTime;
}


/* ==============================================================
 *  ETag / Last-Modified 工具
 * ============================================================== */

/* FILETIME → HTTP 日期字符串，如 "Tue, 25 Mar 2026 12:00:00 GMT" */
static void filetime_to_http_date(const FILETIME *ft, char *buf, size_t sz)
{
    ULONGLONG ll = ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    ll -= 116444736000000000ULL;          /* Windows epoch 转 Unix epoch */
    time_t t = (time_t)(ll / 10000000ULL);
    struct tm *gmt = gmtime(&t);
    if (gmt) strftime(buf, sz, "%a, %d %b %Y %H:%M:%S GMT", gmt);
    else     strncpy(buf, "Thu, 01 Jan 1970 00:00:00 GMT", sz);
}

/* ETag 生成：基于 mtime（高低 32 位）+ 文件大小 */
static void compute_etag(char etag[48], const FILETIME *mtime, DWORD file_size)
{
    snprintf(etag, 48, "\"%08lX%08lX-%lX\"",
             (unsigned long)mtime->dwHighDateTime,
             (unsigned long)mtime->dwLowDateTime,
             (unsigned long)file_size);
}

/*
 * etag_matches — 检查 if_none_match 列表中是否包含给定 ETag。
 * 支持单值和逗号分隔的多值列表（如 \"abc\", \"def\"\uff09。
 */
static bool etag_matches(const char *if_none_match, const char *etag)
{
    if (!if_none_match || !if_none_match[0] || !etag || !etag[0]) return false;
    string_view inm = sv_from_cstr(if_none_match);
    if (sv_equal_cstr(inm, "*")) return true;
    return sv_contains(inm, sv_from_cstr(etag));
}

/* 构建 304 Not Modified 响应头 */
static char *sf_build_304_header(const char *etag, const char *last_modified,
                                  int keep_alive, int *out_len)
{
    char buf[512];
    char date[64];
    time_t now = time(NULL);
    struct tm *gmt = gmtime(&now);
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", gmt);

    int n = snprintf(buf, sizeof(buf),
        "HTTP/1.1 304 Not Modified\r\n"
        "Server: IOCP-Server\r\n"
        "Date: %s\r\n"
        "ETag: %s\r\n"
        "Last-Modified: %s\r\n"
        // "Cache-Control: no-cache\r\n"
        "Connection: %s\r\n"
        "\r\n",
        date,
        etag          ? etag          : "",
        last_modified ? last_modified : "",
        keep_alive ? "keep-alive" : "close");

    char *header = (char *)malloc(n);
    if (header) { memcpy(header, buf, n); *out_len = n; }
    return header;
}


/* ==============================================================
 *  后台扫描：递归遍历目录
 * ============================================================== */

/*
 * 扫描一个目录，把发现的文件放入 new_index hashmap。
 * root_len 是 g_root_dir 的字符长度，用来截取 URI 路径。
 */
static void scan_dir(const char *dir, int root_len, hashmap_t *new_index)
{
    char pattern[MAX_PATH];
    snprintf(pattern, MAX_PATH, "%s\\*", dir);

    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        /* 跳过 . 和 .. */
        if (fd.cFileName[0] == '.' &&
            (fd.cFileName[1] == '\0' ||
             (fd.cFileName[1] == '.' && fd.cFileName[2] == '\0')))
            continue;

        char full[MAX_PATH];
        snprintf(full, MAX_PATH, "%s\\%s", dir, fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            /* 递归子目录 */
            scan_dir(full, root_len, new_index);
        } else {
            /* 构建 URI：把 disk_path 的根前缀去掉，\ 转 / */
            char uri[MAX_PATH];
            const char *rel = full + root_len; /* 从根目录后开始 */
            int j = 0;
            for (int i = 0; rel[i] && j < MAX_PATH - 1; i++)
                uri[j++] = (rel[i] == '\\') ? '/' : rel[i];
            uri[j] = '\0';

            /* 构建条目 */
            sf_entry_t *e = (sf_entry_t *)calloc(1, sizeof(sf_entry_t));
            if (!e) continue;

            strncpy(e->uri, uri, MAX_PATH - 1);
            strncpy(e->disk_path, full, MAX_PATH - 1);
            e->mime      = sf_mime_type(uri);
            e->file_size = (fd.nFileSizeHigh == 0) ? fd.nFileSizeLow : 0xFFFFFFFF;
            e->mtime     = fd.ftLastWriteTime;
            e->is_large  = (e->file_size >= SF_SMALL_THRESHOLD);
            compute_etag(e->etag, &e->mtime, e->file_size);
            filetime_to_http_date(&e->mtime, e->last_modified, sizeof(e->last_modified));

            /* 从旧索引中迁移缓存（如果文件没改动） */
            AcquireSRWLockShared(&g_lock);
            sf_entry_t *old = (sf_entry_t *)hm_get(g_index, uri);
            if (old && filetime_eq(&old->mtime, &e->mtime) && old->cached_body) {
                /* 文件未变，迁移已有缓存，避免重新读盘 */
                e->cached_body    = old->cached_body;
                e->cached_gz_body = old->cached_gz_body;
                e->cached_gz_len  = old->cached_gz_len;
                e->access_count   = old->access_count;
                e->last_access    = old->last_access;
                old->cached_body    = NULL;  /* 防止旧条目释放时 free */
                old->cached_gz_body = NULL;
            }
            ReleaseSRWLockShared(&g_lock);

            /* 小文件且未迁移到缓存 → 预加载 */
            if (!e->is_large && !e->cached_body) {
                entry_load_body(e);
            }

            hm_set(new_index, e->uri, e);
        }
    } while (FindNextFileA(hFind, &fd));

    FindClose(hFind);
}


/* 释放旧索引中所有条目 */
static bool free_old_entry(const void *key, void *value, void *udata)
{
    (void)key; (void)udata;
    entry_free((sf_entry_t *)value);
    return true;
}


/* 执行一次完整扫描并原子替换索引 */
static void sf_do_scan(void)
{
    hashmap_t *new_index = hm_new(hm_hash_str, hm_eq_str);
    if (!new_index) return;

    int root_len = (int)strlen(g_root_dir);
    scan_dir(g_root_dir, root_len, new_index);

    /* 写锁：原子替换索引 */
    AcquireSRWLockExclusive(&g_lock);
    hashmap_t *old_index = g_index;
    g_index = new_index;

    /* 在新索引上执行淘汰 */
    sf_evict_if_needed();
    ReleaseSRWLockExclusive(&g_lock);

    /* 旧索引的条目在新索引中已被迁移或不再需要 */
    if (old_index) {
        hm_foreach(old_index, free_old_entry, NULL);
        hm_free(old_index);
    }

    // printf("[StaticFile] Scan complete: %zu files indexed, cache %.1f KB\n",
    //        hm_count(new_index),
    //        (double)g_cache_used / 1024.0);
}


/* 后台扫描线程 */
static DWORD WINAPI scan_thread_proc(LPVOID param)
{
    (void)param;
    while (InterlockedCompareExchange(&g_running, 1, 1) == 1) {
        sf_do_scan();

        /* 可中断的睡眠：每 500ms 检查一次 g_running */
        for (int i = 0; i < g_scan_interval * 2; i++) {
            if (InterlockedCompareExchange(&g_running, 1, 1) != 1) break;
            Sleep(500);
        }
    }
    return 0;
}


/* ==============================================================
 *  公开 API
 * ============================================================== */

void sf_init(const char *root_dir, int scan_interval)
{
    if (!root_dir) return;

    strncpy(g_root_dir, root_dir, MAX_PATH - 1);
    g_root_dir[MAX_PATH - 1] = '\0';

    /* 规范化末尾 */
    size_t len = strlen(g_root_dir);
    while (len > 0 && (g_root_dir[len - 1] == '/' || g_root_dir[len - 1] == '\\'))
        g_root_dir[--len] = '\0';

    g_scan_interval = (scan_interval > 0) ? scan_interval : SF_SCAN_INTERVAL_DEFAULT;

    InitializeSRWLock(&g_lock);
    g_index = hm_new(hm_hash_str, hm_eq_str);

    /* 首次同步扫描（阻塞），确保启动后立即可用 */
    sf_do_scan();

    /* 启动后台扫描线程 */
    InterlockedExchange(&g_running, 1);
    g_scan_thread = CreateThread(NULL, 0, scan_thread_proc, NULL, 0, NULL);

    printf("[SERVER: Info] Static file root: %s (scan every %ds)\n",
           g_root_dir, g_scan_interval);
}


void sf_set_cache_limit(uint64_t max_bytes)
{
    g_cache_limit = max_bytes;
    /* 立即检查是否需要淘汰 */
    AcquireSRWLockExclusive(&g_lock);
    sf_evict_if_needed();
    ReleaseSRWLockExclusive(&g_lock);
}


sf_result_t sf_serve(const char *uri_path, int keep_alive, int accept_gzip,
                     const char *if_none_match)
{
    sf_result_t r = {0};
    r.hFile = INVALID_HANDLE_VALUE;

    if (!sf_path_safe(uri_path) || !g_index) return r;

    /* 读锁查索引 */
    AcquireSRWLockShared(&g_lock);
    sf_entry_t *e = (sf_entry_t *)hm_get(g_index, uri_path);
    if (!e) {
        ReleaseSRWLockShared(&g_lock);
        return r;
    }

    /* 更新访问统计（原子操作，持有读锁即可） */
    InterlockedIncrement(&e->access_count);
    InterlockedExchange(&e->last_access, (LONG)GetTickCount());

    /* ==== ETag 条件请求判断（If-None-Match）==== */
    if (etag_matches(if_none_match, e->etag)) {
        /* ETag 匹配 → 304 Not Modified，无需传输文件体 */
        int h304_len = 0;
        char *h304 = sf_build_304_header(e->etag, e->last_modified,
                                          keep_alive, &h304_len);
        ReleaseSRWLockShared(&g_lock);
        if (h304) {
            r.found        = true;
            r.not_modified = true;
            r.header       = h304;
            r.header_len   = h304_len;
        }
        return r;
    }

    /* 构建响应头（初始不带 gzip，小文件 gzip 路径会重建） */
    int header_len = 0;
    char *header = sf_build_header(e->mime, e->file_size, &header_len, keep_alive, 0,
                                   e->etag, e->last_modified);
    if (!header) {
        ReleaseSRWLockShared(&g_lock);
        return r;
    }

    r.found      = true;
    r.header     = header;
    r.header_len = header_len;
    r.file_size  = e->file_size;
    r.is_large   = e->is_large;
    r.is_gzip    = false;  /* 默认不压缩 */

    /* 小文件：尝试 gzip 路径 */
    if (!e->is_large)
    {
        int try_gz = accept_gzip && gzip_mime_compressible(e->mime);

        if (try_gz && e->cached_body)
        {
            /* 按需建立 gz 缓存（仅建立一次） */
            if (!e->cached_gz_body) {
                char  *gz  = NULL;
                size_t gsz = 0;
                if (gzip_compress(e->cached_body, e->file_size, &gz, &gsz) == 0) {
                    e->cached_gz_body = gz;
                    e->cached_gz_len  = (int)gsz;
                }
            }

            if (e->cached_gz_body) {
                /* 使用压缩缓存 */
                free(header);  /* 重建含 gzip 头的版本 */
                int gz_header_len = 0;
                header = sf_build_header(e->mime, (DWORD)e->cached_gz_len,
                                         &gz_header_len, keep_alive, 1,
                                         e->etag, e->last_modified);
                if (!header) {
                    ReleaseSRWLockShared(&g_lock);
                    r.found = false; return r;
                }
                r.header     = header;
                r.header_len = gz_header_len;
                r.file_size  = (DWORD)e->cached_gz_len;

                r.body = (char *)malloc(e->cached_gz_len);
                if (r.body) {
                    memcpy(r.body, e->cached_gz_body, e->cached_gz_len);
                    r.body_len = e->cached_gz_len;
                    r.is_gzip  = true;
                } else {
                    free(header); r.found = false; r.header = NULL;
                }
                ReleaseSRWLockShared(&g_lock);
                return r;
            }
        }

        if (e->cached_body) {
            /* 小文件普通路径（无 gz 或客户端不支持） */
            free(header);
            int plain_header_len = 0;
            header = sf_build_header(e->mime, e->file_size, &plain_header_len,
                                     keep_alive, 0, e->etag, e->last_modified);
            if (!header) {
                ReleaseSRWLockShared(&g_lock);
                r.found = false; return r;
            }
            r.header     = header;
            r.header_len = plain_header_len;

            r.body = (char *)malloc(e->file_size);
            if (r.body) {
                memcpy(r.body, e->cached_body, e->file_size);
                r.body_len = (int)e->file_size;
            } else {
                free(header); r.found = false; r.header = NULL;
            }
            ReleaseSRWLockShared(&g_lock);
        } else {
        char disk[MAX_PATH];
        strncpy(disk, e->disk_path, MAX_PATH);
        DWORD fsize = e->file_size;
        ReleaseSRWLockShared(&g_lock);

        HANDLE hf = CreateFileA(disk, GENERIC_READ, FILE_SHARE_READ,
                                NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            free(header); r.found = false; r.header = NULL;
            return r;
        }
        r.body = (char *)malloc(fsize);
        if (r.body) {
            DWORD rd = 0;
            ReadFile(hf, r.body, fsize, &rd, NULL);
            r.body_len = (int)rd;
        } else {
            free(header); r.found = false; r.header = NULL;
        }
        CloseHandle(hf);
        }   /* end else (!e->cached_body) */
    } else {
        /* 大文件：按需打开句柄 */
        char disk[MAX_PATH];
        strncpy(disk, e->disk_path, MAX_PATH);
        ReleaseSRWLockShared(&g_lock);

        HANDLE hf = CreateFileA(disk, GENERIC_READ, FILE_SHARE_READ,
                                NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            free(header); r.found = false; r.header = NULL;
            return r;
        }
        r.hFile    = hf;
        r.body     = NULL;
        r.body_len = 0;
    }

    return r;
}


void sf_result_free(sf_result_t *r)
{
    if (!r) return;
    if (r->header) { free(r->header); r->header = NULL; }
    if (r->body)   { free(r->body);   r->body   = NULL; }
    if (r->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(r->hFile);
        r->hFile = INVALID_HANDLE_VALUE;
    }
}


void sf_shutdown(void)
{
    InterlockedExchange(&g_running, 0);
    if (g_scan_thread) {
        WaitForSingleObject(g_scan_thread, 30000);
        CloseHandle(g_scan_thread);
        g_scan_thread = NULL;
    }

    AcquireSRWLockExclusive(&g_lock);
    if (g_index) {
        hm_foreach(g_index, free_old_entry, NULL);
        hm_free(g_index);
        g_index = NULL;
    }
    ReleaseSRWLockExclusive(&g_lock);
}
