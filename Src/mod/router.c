/* 
    *  Copyright 2023 Ajax
    *
    *  Licensed under the Apache License, Version 2.0 (the "License");
    *  you may not use this file except in compliance with the License.
    *
    *  You may obtain a copy of the License at
    *
    *    http://www.apache.org/licenses/LICENSE-2.0
    *    
    *  Unless required by applicable law or agreed to in writing, software
    *  distributed under the License is distributed on an "AS IS" BASIS,
    *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
    *  See the License for the specific language governing permissions and
    *  limitations under the License. 
    *
    */

/*
 * router 模块（支持 HTTP 方法路由 + 路径参数捕获）
 *
 * 精确路由：hashmap  key = "METHOD /path"，O(1) 查找
 * 模式路由：线性列表，支持 :param（单段）和 *wildcard（剩余路径）
 *
 * 路径参数写入 req->route_params（hashmap），可通过
 *   req_get_route_param(req, "id", buf) 读取。
 */

#include "router.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

/* ---- 精确路由 hashmap ---- */
/* key 格式: "METHOD /path"，例如 "GET /api/users" */
static hashmap_t *g_routes = NULL;

/* ---- 模式路由列表 ---- */
#define PATTERN_MAX 128

typedef struct {
    char    method[HTTP_METHOD_MAX];  /* 空字符串 = 任意方法 */
    char    pattern[HTTP_URI_MAX];    /* "/users/:id", "/files/*rest" */
    view_fn fn;
} route_pattern_t;

static route_pattern_t g_patterns[PATTERN_MAX];
static int             g_pattern_count = 0;


/* ---- 内部工具函数 ---- */

/* 判断路径是否包含模式段（含 : 或 *） */
static bool has_pattern(const char *path)
{
    return (strchr(path, ':') != NULL || strchr(path, '*') != NULL);
}

/* 构建 hashmap 键：METHOD + 空格 + path */
static void make_key(char *buf, size_t sz,
                     const char *method, const char *path)
{
    snprintf(buf, sz, "%s %s", method, path);
}

/*
 * pattern_match — 将 pattern 与 path 逐段对比。
 *
 * :name  — 捕获单路径段（不含 '/'），存入 req->route_params["name"]
 * *name  — 贪婪捕获当前段及之后的所有路径，存入 req->route_params["name"]
 *
 * 成功时将捕获参数写入 req->route_params（若 req != NULL）。
 * 返回 true = 匹配；false = 不匹配。
 */
bool router_pattern_match(const char *pattern, const char *path, request_t *req)
{
    char pat[HTTP_URI_MAX];
    char uri[HTTP_URI_MAX];
    strncpy(pat, pattern, HTTP_URI_MAX - 1);  pat[HTTP_URI_MAX - 1] = '\0';
    strncpy(uri, path,    HTTP_URI_MAX - 1);  uri[HTTP_URI_MAX - 1] = '\0';

    char *pp = pat;
    char *up = uri;

    /* 临时存捕获结果，全路径匹配确认后再写入 req */
    char param_keys[16][64]  = {{0}};
    char param_vals[16][256] = {{0}};
    int  param_cnt = 0;

    while (*pp || *up)
    {
        /* 同步消耗 '/' */
        if (*pp == '/') {
            if (*up != '/') return false;
            pp++; up++;
            continue;
        }

        /* 取 pattern 段（到下一个 '/' 或结束） */
        char pseg[HTTP_URI_MAX] = {0};
        int plen = 0;
        while (*pp && *pp != '/') pseg[plen++] = *pp++;

        /* 取 path 段（到下一个 '/' 或结束） */
        char useg[HTTP_URI_MAX] = {0};
        int ulen = 0;
        while (*up && *up != '/') useg[ulen++] = *up++;

        if (pseg[0] == ':') {
            /* :param — 捕获单段 */
            if (ulen == 0) return false;   /* 段为空不匹配 */
            if (param_cnt < 16) {
                strncpy(param_keys[param_cnt], pseg + 1, 63);
                strncpy(param_vals[param_cnt], useg,     255);
                param_cnt++;
            }
        } else if (pseg[0] == '*') {
            /* *wildcard — 贪婪匹配：useg + 剩余 up（含 '/'） */
            const char *name = (pseg[1] ? pseg + 1 : "wildcard");
            if (param_cnt < 16) {
                char rest[HTTP_URI_MAX] = {0};
                snprintf(rest, sizeof(rest), "%s%s", useg, up);
                strncpy(param_keys[param_cnt], name, 63);
                strncpy(param_vals[param_cnt], rest, 255);
                param_cnt++;
            }
            /* 消耗 pattern 和 path 剩余部分 */
            pp += strlen(pp);
            up += strlen(up);
            break;
        } else {
            /* 精确段匹配 */
            if (strcmp(pseg, useg) != 0) return false;
        }
    }

    /* 两者都消耗完才算完全匹配 */
    if (*pp != '\0' || *up != '\0') return false;

    /* 写入 route_params */
    if (param_cnt > 0 && req) {
        if (!req->route_params)
            req->route_params = hm_new(hm_hash_str, hm_eq_str);
        for (int i = 0; i < param_cnt; i++) {
            char *k = _strdup(param_keys[i]);
            char *v = _strdup(param_vals[i]);
            if (k && v) {
                hm_set(req->route_params, k, v);
            } else {
                free(k);
                free(v);
            }
        }
    }

    return true;
}


/* ---- 公开 API ---- */

void router_init(void)
{
    g_routes        = hm_new(hm_hash_str, hm_eq_str);
    g_pattern_count = 0;
    printf("[SERVER: Info] Router init successfully...\n");
}

void router_add(const char *method, const char *path, view_fn fn)
{
    if (!g_routes || !method || !path || !fn) return;

    if (has_pattern(path)) {
        /* 模式路由：加入线性列表 */
        if (g_pattern_count >= PATTERN_MAX) {
            fprintf(stderr, "[Router] ERROR: pattern route table full (%d max)\n",
                    PATTERN_MAX);
            return;
        }
        route_pattern_t *rp = &g_patterns[g_pattern_count++];
        strncpy(rp->method,  method, HTTP_METHOD_MAX - 1);
        rp->method[HTTP_METHOD_MAX - 1] = '\0';
        strncpy(rp->pattern, path,   HTTP_URI_MAX    - 1);
        rp->pattern[HTTP_URI_MAX - 1] = '\0';
        rp->fn = fn;
    } else {
        /* 精确路由：key = "METHOD /path" */
        char key_buf[HTTP_METHOD_MAX + HTTP_URI_MAX + 2];
        make_key(key_buf, sizeof(key_buf), method, path);
        char *key = _strdup(key_buf);
        if (key) hm_set(g_routes, key, (void *)fn);
    }
}

void router_add_app(view_fn fns[], const char *keys[],
                    const char *methods[], const char *app_name)
{
    if (!g_routes || !fns || !keys || !app_name) return;

    for (int i = 0; fns[i] != NULL && keys[i] != NULL; i++) {
        char buf[HTTP_URI_MAX] = {0};
        snprintf(buf, sizeof(buf), "/%s%s", app_name, keys[i]);
        const char *m = (methods && methods[i]) ? methods[i] : "GET";
        router_add(m, buf, fns[i]);
    }
}

view_fn router_match(const char *method, const char *path, request_t *req)
{
    if (!g_routes || !method || !path) return NULL;

    /* 1. 精确匹配 */
    char key_buf[HTTP_METHOD_MAX + HTTP_URI_MAX + 2];
    make_key(key_buf, sizeof(key_buf), method, path);
    view_fn fn = (view_fn)hm_get(g_routes, key_buf);
    if (fn) return fn;

    /* 2. 模式匹配（按注册顺序，先注册先匹配） */
    for (int i = 0; i < g_pattern_count; i++) {
        route_pattern_t *rp = &g_patterns[i];
        /* 方法过滤：空字符串表示任意方法 */
        if (rp->method[0] != '\0' &&
            strcmp(rp->method, method) != 0) continue;
        if (router_pattern_match(rp->pattern, path, req)) return rp->fn;
    }

    return NULL;
}

res_buf_t router_dispatch(request_t *req)
{
    if (!req) return res_build_404();
    view_fn fn = router_match(req->method, req->path, req);
    if (fn) return fn(req);
    return res_build_404();
}


/* 释放所有精确路由的 key */
static bool free_route_key(const void *key, void *val, void *udata)
{
    (void)val; (void)udata;
    free((void *)key);
    return true;
}

void router_free(void)
{
    if (!g_routes) return;
    hm_foreach(g_routes, free_route_key, NULL);
    hm_free(g_routes);
    g_routes        = NULL;
    g_pattern_count = 0;
}