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
 * session 模块（独立版）
 *
 * g_sessions: hashmap  session_id(strdup) → session_t*(heap)
 * session_t.data: hashmap  key(strdup) → value(strdup)
 *
 * 线程安全：所有公开接口在操作 g_sessions 前后加锁。
 */

#include "session.h"

/* ================================================================
 * 全局 session 仓库 + 平台锁
 * ================================================================ */
static hashmap_t *g_sessions = NULL;

#ifdef _WIN32
static CRITICAL_SECTION sess_cs;
#define SESS_LOCK()   EnterCriticalSection(&sess_cs)
#define SESS_UNLOCK() LeaveCriticalSection(&sess_cs)
#else
static pthread_mutex_t sess_mutex = PTHREAD_MUTEX_INITIALIZER;
#define SESS_LOCK()   pthread_mutex_lock(&sess_mutex)
#define SESS_UNLOCK() pthread_mutex_unlock(&sess_mutex)
#endif


/* ================================================================
 * 内部工具
 * ================================================================ */

/* 生成 SESSION_ID_LEN 长度的随机字符串 */
static void gen_random_id(char *out, int len)
{
	static const char chars[] =
		"abcdefghijklmnopqrstuvwxyz"
		"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
		"0123456789";
	static int seeded = 0;
	if (!seeded) {
		srand((unsigned int)time(NULL));
		seeded = 1;
	}
	for (int i = 0; i < len; i++) {
		out[i] = chars[rand() % (sizeof(chars) - 1)];
	}
	out[len] = '\0';
}

/* hm_foreach 回调：释放 session_t.data 中的 key 和 value */
static bool free_session_data_entry(const void *key, void *value, void *udata)
{
	(void)udata;
	free((void *)key);
	free(value);
	return true;
}

/* 释放单个 session_t（含其 data hashmap） */
static void session_free_one(session_t *sess)
{
	if (!sess) return;
	if (sess->data) {
		hm_foreach(sess->data, free_session_data_entry, NULL);
		hm_free(sess->data);
	}
	free(sess);
}

/* hm_foreach 回调：释放 g_sessions 中的 key(session_id) 和 value(session_t*) */
static bool free_sessions_entry(const void *key, void *value, void *udata)
{
	(void)udata;
	free((void *)key);
	session_free_one((session_t *)value);
	return true;
}

/* 查找 session，不加锁（调用方自行加锁） */
static session_t *find_session_nolock(const char *session_id)
{
	if (!g_sessions || !session_id) return NULL;
	session_t *sess = (session_t *)hm_get(g_sessions, session_id);
	if (!sess) return NULL;

	/* 检查过期 */
	time_t now = time(NULL);
	if (now - sess->created > sess->expire) {
		return NULL;	/* 过期，但不自动删除 */
	}
	return sess;
}

/* 从 request Cookie 中提取 session ID */
static void extract_session_id(const request_t *req, char *out, int out_len)
{
	out[0] = '\0';
	req_get_session_str(req, out);
}


/* ================================================================
 * 公共接口
 * ================================================================ */

void session_init(void)
{
#ifdef _WIN32
	InitializeCriticalSection(&sess_cs);
#endif
	g_sessions = hm_new(hm_hash_str, hm_eq_str);
	printf("[SERVER: Info] session init successfully...\n");
}


void session_create(char *session_id_out, const char *key, const char *value)
{
	/* 生成随机 ID */
	gen_random_id(session_id_out, SESSION_ID_LEN);

	/* 创建 session_t */
	session_t *sess = (session_t *)malloc(sizeof(session_t));
	if (!sess) return;
	memset(sess, 0, sizeof(*sess));
	memcpy(sess->id, session_id_out, SESSION_ID_LEN + 1);
	sess->created = time(NULL);
	sess->expire  = SESSION_EXPIRE_DEFAULT;
	sess->data    = hm_new(hm_hash_str, hm_eq_str);

	/* 存入第一对 kv */
	if (key && value) {
		hm_set(sess->data, _strdup(key), _strdup(value));
	}

	SESS_LOCK();
	hm_set(g_sessions, _strdup(session_id_out), sess);
	SESS_UNLOCK();
}


const char *session_get(const char *session_id, const char *key)
{
	SESS_LOCK();
	session_t *sess = find_session_nolock(session_id);
	const char *val = NULL;
	if (sess && sess->data) {
		val = (const char *)hm_get(sess->data, key);
	}
	SESS_UNLOCK();
	return val;
}


const char *session_get_r(const request_t *req, const char *key)
{
	char sid[SESSION_ID_LEN + 16] = {0};
	extract_session_id(req, sid, sizeof(sid));
	if (sid[0] == '\0') return NULL;
	return session_get(sid, key);
}


int session_set(const char *session_id, const char *key, const char *value)
{
	SESS_LOCK();
	session_t *sess = find_session_nolock(session_id);
	if (!sess) { SESS_UNLOCK(); return 0; }

	/* 如果 key 已存在，释放旧 value 后覆盖；否则插入新 key */
	char *old_val = (char *)hm_get(sess->data, key);
	if (old_val) {
		free(old_val);
		/* hm_set 更新 value 指针，key 指针不变（内容相同） */
		hm_set(sess->data, key, _strdup(value));
	} else {
		hm_set(sess->data, _strdup(key), _strdup(value));
	}

	SESS_UNLOCK();
	return 1;
}


int session_set_r(const request_t *req, const char *key, const char *value)
{
	char sid[SESSION_ID_LEN + 16] = {0};
	extract_session_id(req, sid, sizeof(sid));
	if (sid[0] == '\0') return 0;
	return session_set(sid, key, value);
}


int session_del(const char *session_id, const char *key)
{
	SESS_LOCK();
	session_t *sess = find_session_nolock(session_id);
	if (!sess) { SESS_UNLOCK(); return 0; }

	/* 先取旧 value 释放，再从 hashmap 删除 */
	char *old_val = (char *)hm_get(sess->data, key);
	if (old_val) {
		free(old_val);
		hm_del(sess->data, key);
		SESS_UNLOCK();
		return 1;
	}

	SESS_UNLOCK();
	return 0;
}


int session_destroy(const char *session_id)
{
	SESS_LOCK();
	session_t *sess = (session_t *)hm_get(g_sessions, session_id);
	if (!sess) { SESS_UNLOCK(); return 0; }
	hm_del(g_sessions, session_id);
	SESS_UNLOCK();

	session_free_one(sess);
	return 1;
}


void session_free(void)
{
	SESS_LOCK();
	if (g_sessions) {
		hm_foreach(g_sessions, free_sessions_entry, NULL);
		hm_free(g_sessions);
		g_sessions = NULL;
	}
	SESS_UNLOCK();
}
