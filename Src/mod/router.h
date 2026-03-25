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

#ifndef __ROUTER_INCLUDE__
#define __ROUTER_INCLUDE__

/*
 * router 模块（独立版）
 *
 * 基于 lib/hashmap 的 O(1) 路由分发。
 * view 函数签名：接收 request_t*，返回 res_buf_t（不做任何网络 I/O）。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "request.h"
#include "response.h"
#include "../lib/hashmap/hashmap.h"

/* view 函数类型：解析后的请求 → HTTP 响应缓冲区 */
typedef res_buf_t (*view_fn)(const request_t *req);

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化路由表（内部创建 hashmap） */
void router_init(void);

/*
 * 注册单条路由。
 *   method  — HTTP 方法字符串，如 "GET"、"POST"、"DELETE" 等。
 *   path    — 路径字符串，支持普通路径和模式路径：
 *              普通：  "/api/users"         → 存入 hashmap， O(1) 匹配
 *              模式：  "/users/:id"         → :id 捕获单段参数
 *              模式：  "/files/*path"       → *path 贪婪捕获剩余路径
 *   fn      — 处理函数
 */
void router_add(const char *method, const char *path, view_fn fn);

/*
 * 批量注册 app 路由：
 *   fns[i] 对应 keys[i] 和 methods[i]， 以 NULL 结尾。
 *   methods 可为 NULL，默认全部为 "GET"。
 *   终止注册路径为 "/、app_name、keys[i]"。
 */
void router_add_app(view_fn fns[], const char *keys[],
                    const char *methods[], const char *app_name);

/*
 * 路由匹配：先精确匹配 hashmap，再尝试模式路由。
 * 若命中模式路由，捕获的参数写入 req->route_params。
 * 返回 view_fn 或 NULL。
 */
view_fn router_match(const char *method, const char *path, request_t *req);

/*
 * 底层模式匹配函数（供 Lua 引擎复用）：
 *   将 pattern 与 path 逐段对比，命中时将捕获参数写入 req->route_params。
 *   返回 true = 匹配。
 */
bool router_pattern_match(const char *pattern, const char *path, request_t *req);

/*
 * 路由分发：内部调用 router_match，找不到返回 404。
 */
res_buf_t router_dispatch(request_t *req);

/* 释放路由表 */
void router_free(void);

#ifdef __cplusplus
}
#endif

#endif /* __ROUTER_INCLUDE__ */