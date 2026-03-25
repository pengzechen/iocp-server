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

#ifndef __LOG_INCLUDE__
#define __LOG_INCLUDE__


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <unistd.h>
#  include <pthread.h>
#endif

#include "../lib/list/list.h"


// 定义日志级别
#define LOG_LEVEL_INFO  0
#define LOG_LEVEL_DEBUG 1
#define LOG_LEVEL_WARN  2
#define LOG_LEVEL_ERROR 3

// 定义日志格式
#define LOG_FORMAT "[%d] %s %s:%d\n"

// 定义日志文件名和大小
#define LOG_FILE_NAME "server.log"
#define LOG_FILE_SIZE (1024 * 1024 * 10)  // 10MB

// 定义日志缓冲区大小
#define LOG_BUFFER_SIZE 2048

// 定义日志记录（内嵌 list_node_t 用于队列管理）
typedef struct {
    int level;              // 日志级别
    char message[1024];     // 日志内容
    char filename[256];     // 日志文件名
    int line;               // 日志所在行数
    list_node_t node;       // 侵入式链表节点
} log_record_t;


#ifdef __cplusplus
extern "C" {
#endif

/*
 * 可选：在 log_init() 之前调用，设置日志文件名和最低记录级别。
 * 若不调用，使用 LOG_FILE_NAME 和 LOG_LEVEL_INFO 作为默认值。
 *   min_level: LOG_LEVEL_INFO(0) / LOG_LEVEL_DEBUG(1) /
 *              LOG_LEVEL_WARN(2) / LOG_LEVEL_ERROR(3)
 */
extern void log_configure(const char *file, int min_level);

extern void log_init();

extern void log_write(int level, const char *filename, int line, const char *format, ...);

extern void log_info(const char *filename, int line, const char *format, ...);

extern void log_debug(const char *filename, int line, const char *format, ...);

extern void log_warn(const char *filename, int line, const char *format, ...);

extern void log_error(const char *filename, int line, const char *format, ...);

#ifdef __cplusplus
}		/* end of the 'extern "C"' block */
#endif


#endif  // __LOG_INCLUDE__