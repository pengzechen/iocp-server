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
 * router 模块（独立版）
 *
 * 使用 lib/hashmap 存储 path → view_fn 映射，O(1) 查找。
 * 所有 key（路径字符串）由 router 自行 strdup，在 router_free 中释放。
 */

#include "router.h"

/* 全局路由表 */
static hashmap_t *g_routes = NULL;


void router_init(void)
{
	g_routes = hm_new(hm_hash_str, hm_eq_str);
	printf("[SERVER: Info] Router init successfully...\n");
}


void router_add(const char *path, view_fn fn)
{
	if (!g_routes || !path || !fn) return;

	/* hashmap 的 key 需要持久化，strdup 一份 */
	char *key = _strdup(path);
	if (!key) return;

	hm_set(g_routes, key, (void *)fn);
}


void router_add_app(view_fn fns[], const char *keys[], const char *app_name)
{
	if (!g_routes || !fns || !keys || !app_name) return;

	for (int i = 0; fns[i] != NULL && keys[i] != NULL; i++) {
		char buf[512] = {0};
		snprintf(buf, sizeof(buf), "/%s%s", app_name, keys[i]);
		router_add(buf, fns[i]);
	}
}


res_buf_t router_dispatch(const request_t *req)
{
	if (!g_routes || !req) return res_build_404();

	view_fn fn = (view_fn)hm_get(g_routes, req->path);
	if (fn) {
		return fn(req);
	}

	return res_build_404();
}


view_fn router_find(const char *path)
{
	if (!g_routes || !path) return NULL;
	return (view_fn)hm_get(g_routes, path);
}


/* 释放所有 strdup 的 key，然后释放 hashmap */
static bool free_route_key(const void *key, void *val, void *udata)
{
	(void)val;
	(void)udata;
	free((void *)key);
	return true;   /* 继续遍历 */
}

void router_free(void)
{
	if (!g_routes) return;
	hm_foreach(g_routes, free_route_key, NULL);
	hm_free(g_routes);
	g_routes = NULL;
}