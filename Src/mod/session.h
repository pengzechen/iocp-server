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

#ifndef __SESSION_INCLUDE__
#define __SESSION_INCLUDE__

/*
 * session 模块（独立版）
 *
 * 基于 lib/hashmap 的内存 session 存储。
 * 每个 session 由一个随机 ID 标识，内部用独立的 hashmap 存 key→value。
 * 所有接口线程安全（Windows CRITICAL_SECTION / POSIX pthread_mutex）。
 *
 * 结构:  g_sessions (hashmap)  session_id → session_t*
 *        session_t.data (hashmap)  key → strdup(value)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "request.h"
#include "../lib/hashmap/hashmap.h"

#ifdef _WIN32
#  include <windows.h>
#else
#  include <pthread.h>
#endif

#define SESSION_ID_LEN       10            /* 随机 ID 长度 */
#define SESSION_EXPIRE_DEFAULT (60 * 5)    /* 默认过期秒数 */

/* 单条 session */
typedef struct {
	char         id[SESSION_ID_LEN + 1];  /* session ID (null-terminated) */
	hashmap_t   *data;                     /* key → value (均为 strdup 的字符串) */
	time_t       created;
	int          expire;                   /* 过期秒数 */
} session_t;


#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 session 模块 */
void session_init(void);

/*
 * 创建新 session，初始存入一对 key/value。
 * session_id_out 至少 SESSION_ID_LEN+1 字节，用于接收生成的 ID。
 */
void session_create(char *session_id_out, const char *key, const char *value);

/* 通过 session ID 获取数据，找不到或已过期返回 NULL */
const char *session_get(const char *session_id, const char *key);

/* 通过 request Cookie 中的 dmfsession 获取数据 */
const char *session_get_r(const request_t *req, const char *key);

/* 向已有 session 添加/覆盖 key-value，成功返回 1 */
int session_set(const char *session_id, const char *key, const char *value);

/* 通过 request Cookie 设置数据 */
int session_set_r(const request_t *req, const char *key, const char *value);

/* 删除 session 中某个 key，成功返回 1 */
int session_del(const char *session_id, const char *key);

/* 销毁整个 session（连同其所有数据） */
int session_destroy(const char *session_id);

/* 释放 session 模块 */
void session_free(void);

#ifdef __cplusplus
}
#endif

#endif /* __SESSION_INCLUDE__ */