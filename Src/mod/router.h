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

/* 注册单条路由：path → fn */
void router_add(const char *path, view_fn fn);

/*
 * 批量注册路由（app 方式）：
 *   fns[i] 对应 keys[i]，以 NULL 结尾。
 *   最终注册路径为 "/<app_name><keys[i]>"，如 app_name="user", keys[0]="/login"
 *   → 注册 "/user/login"
 */
void router_add_app(view_fn fns[], const char *keys[], const char *app_name);

/*
 * 路由分发：根据 req->path 查找 view 函数并执行。
 * 找到则返回 view 的结果；找不到返回 404。
 */
res_buf_t router_dispatch(const request_t *req);

/* 查找路由：返回 view_fn 或 NULL（不执行） */
view_fn router_find(const char *path);

/* 释放路由表 */
void router_free(void);

#ifdef __cplusplus
}
#endif

#endif /* __ROUTER_INCLUDE__ */