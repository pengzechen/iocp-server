/*
 * middleware.c — 中间件链实现
 *
 * 静态数组注册，O(N) 执行（N = 注册数量，通常 < 10）。
 * 路径匹配：前缀匹配，若 prefix 为 NULL 则全局生效。
 */

#include "middleware.h"
#include <stdio.h>
#include <string.h>

/* ---- 内部类型 ---- */

typedef enum { MW_PHASE_BEFORE, MW_PHASE_AFTER } mw_phase_t;

typedef struct {
    mw_phase_t  phase;
    const char *prefix;      /* NULL = 全局 */
    union {
        mw_before_fn before;
        mw_after_fn  after;
    } fn;
} mw_slot_t;

static mw_slot_t g_slots[MW_MAX_SLOTS];
static int       g_count = 0;


/* ---- 路径前缀匹配 ---- */

static bool prefix_match(const char *prefix, const char *path)
{
    if (!prefix) return true;   /* 全局 */
    size_t plen = strlen(prefix);
    if (plen == 0) return true;
    if (strncmp(path, prefix, plen) != 0) return false;
    /* 要求 prefix 之后是 '/' 或字符串结束，防止 /api 匹配 /apixyz */
    char c = path[plen];
    return (c == '\0' || c == '/' || c == '?');
}


/* ---- 公开 API ---- */

void mw_init(void)
{
    g_count = 0;
    memset(g_slots, 0, sizeof(g_slots));
    printf("[SERVER: Info] Middleware init successfully...\n");
}

void mw_use(mw_before_fn handler)
{
    mw_use_path(NULL, handler);
}

void mw_use_path(const char *prefix, mw_before_fn handler)
{
    if (g_count >= MW_MAX_SLOTS || !handler) return;
    mw_slot_t *s = &g_slots[g_count++];
    s->phase     = MW_PHASE_BEFORE;
    s->prefix    = prefix;     /* 调用者保证生命周期（通常是字面量） */
    s->fn.before = handler;
}

void mw_use_after(mw_after_fn handler)
{
    mw_use_after_path(NULL, handler);
}

void mw_use_after_path(const char *prefix, mw_after_fn handler)
{
    if (g_count >= MW_MAX_SLOTS || !handler) return;
    mw_slot_t *s = &g_slots[g_count++];
    s->phase    = MW_PHASE_AFTER;
    s->prefix   = prefix;
    s->fn.after = handler;
}

bool mw_run_before(const request_t *req, res_buf_t *out)
{
    for (int i = 0; i < g_count; i++) {
        mw_slot_t *s = &g_slots[i];
        if (s->phase != MW_PHASE_BEFORE) continue;
        if (!prefix_match(s->prefix, req->path)) continue;

        mw_action_t action = s->fn.before(req, out);
        if (action == MW_DONE) return true;   /* 短路 */
    }
    return false;
}

void mw_run_after(const request_t *req, res_buf_t *res)
{
    for (int i = 0; i < g_count; i++) {
        mw_slot_t *s = &g_slots[i];
        if (s->phase != MW_PHASE_AFTER) continue;
        if (!prefix_match(s->prefix, req->path)) continue;

        s->fn.after(req, res);
    }
}

void mw_free(void)
{
    g_count = 0;
}
