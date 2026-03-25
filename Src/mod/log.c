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
	*						SERVER LOG MODEL
	*
	*	This model is for server log. When you call "log_init", 
	*	it will open a log file, and start a thread, it will write log
	*	when the queue has entries.
	*
	*	Uses lib/list (intrusive doubly-linked list) as a FIFO queue.
	*	Supports both Windows (CRITICAL_SECTION + CONDITION_VARIABLE)
	*	and POSIX (pthread_mutex + pthread_cond).
	*/

#include "log.h"


// 日志队列
static list_t log_queue;

/* 可配置项（在 log_init 之前由 log_configure() 设置） */
static char g_log_file[256]  = LOG_FILE_NAME;
static int  g_log_min_level  = LOG_LEVEL_INFO;   /* 0 = 全部记录 */


/* ================================================================
 * 平台层：锁 + 条件变量 + 线程创建
 * ================================================================ */
#ifdef _WIN32

static CRITICAL_SECTION   log_cs;
static CONDITION_VARIABLE log_cv;

#define LOG_LOCK()     EnterCriticalSection(&log_cs)
#define LOG_UNLOCK()   LeaveCriticalSection(&log_cs)
#define LOG_WAIT()     SleepConditionVariableCS(&log_cv, &log_cs, INFINITE)
#define LOG_SIGNAL()   WakeConditionVariable(&log_cv)

static DWORD WINAPI log_thread_win(LPVOID arg);

static void log_start_thread(void)
{
	InitializeCriticalSection(&log_cs);
	InitializeConditionVariable(&log_cv);
	HANDLE h = CreateThread(NULL, 0, log_thread_win, NULL, 0, NULL);
	if (h) CloseHandle(h);
}

#else /* POSIX */

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  log_cond  = PTHREAD_COND_INITIALIZER;

#define LOG_LOCK()     pthread_mutex_lock(&log_mutex)
#define LOG_UNLOCK()   pthread_mutex_unlock(&log_mutex)
#define LOG_WAIT()     pthread_cond_wait(&log_cond, &log_mutex)
#define LOG_SIGNAL()   pthread_cond_signal(&log_cond)

static void *log_thread_posix(void *arg);

static void log_start_thread(void)
{
	pthread_t tid;
	pthread_create(&tid, NULL, log_thread_posix, NULL);
	pthread_detach(tid);
}

#endif


/* ================================================================
 * 日志消费线程（从队列取日志写文件）
 * ================================================================ */
static void log_thread_loop(void)
{
	FILE *fp = fopen(g_log_file, "a");
	if (fp == NULL) return;

	while (1) {
		LOG_LOCK();
		while (list_is_empty(&log_queue)) {
			LOG_WAIT();
		}
		list_node_t *node = list_delete_first(&log_queue);
		LOG_UNLOCK();

		log_record_t *record = list_node_parent(node, log_record_t, node);
		fprintf(fp, LOG_FORMAT, record->level, record->message,
				record->filename, record->line);
		fflush(fp);
		free(record);
	}
	/* unreachable */
	fclose(fp);
}

#ifdef _WIN32
static DWORD WINAPI log_thread_win(LPVOID arg)
{
	(void)arg;
	log_thread_loop();
	return 0;
}
#else
static void *log_thread_posix(void *arg)
{
	(void)arg;
	log_thread_loop();
	return NULL;
}
#endif


/* ================================================================
 * 公共接口
 * ================================================================ */

void log_configure(const char *file, int min_level)
{
	if (file && *file) {
		strncpy(g_log_file, file, sizeof(g_log_file) - 1);
		g_log_file[sizeof(g_log_file) - 1] = '\0';
	}
	if (min_level >= LOG_LEVEL_INFO && min_level <= LOG_LEVEL_ERROR)
		g_log_min_level = min_level;
}

void log_init(void)
{
	list_init(&log_queue);
	log_start_thread();
	printf("[SERVER: Info] log init: file=%s level=%d\n", g_log_file, g_log_min_level);
}

void log_write(int level, const char *filename, int line, const char *format, ...)
{
	/* 级别过滤：低于最低级别的日志直接丢弃 */
	if (level < g_log_min_level) return;

	va_list args;
	char message[1024];
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);

	log_record_t *record = (log_record_t *)malloc(sizeof(log_record_t));
	if (!record) return;
	record->level = level;
	strncpy(record->message, message, sizeof(record->message) - 1);
	record->message[sizeof(record->message) - 1] = '\0';
	strncpy(record->filename, filename, sizeof(record->filename) - 1);
	record->filename[sizeof(record->filename) - 1] = '\0';
	record->line = line;
	list_node_init(&record->node);

	LOG_LOCK();
	list_insert_last(&log_queue, &record->node);
	LOG_SIGNAL();
	LOG_UNLOCK();
}

void log_info(const char *filename, int line, const char *format, ...)
{
	va_list args;
	char message[1024];
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	log_write(LOG_LEVEL_INFO, filename, line, "%s", message);
}

void log_debug(const char *filename, int line, const char *format, ...)
{
	va_list args;
	char message[1024];
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	log_write(LOG_LEVEL_DEBUG, filename, line, "%s", message);
}

void log_warn(const char *filename, int line, const char *format, ...)
{
	va_list args;
	char message[1024];
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	log_write(LOG_LEVEL_WARN, filename, line, "%s", message);
}

void log_error(const char *filename, int line, const char *format, ...)
{
	va_list args;
	char message[1024];
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	log_write(LOG_LEVEL_ERROR, filename, line, "%s", message);
}

