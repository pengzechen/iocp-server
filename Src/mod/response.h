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

#ifndef __RESPONSE_INCLUDE__
#define __RESPONSE_INCLUDE__

/*
 * response 模块（独立版）
 *
 * 不依赖 dmfserver 框架，不直接发送数据。
 * 只负责构建 HTTP 响应到调用者提供的缓冲区。
 * 调用者（如 main2 IOCP）负责实际的网络发送。
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define RES_BUF_SIZE (1024 * 1024)   /* 最大响应缓冲区 1MB */

typedef struct _Response {
	char Server[64];
	char Date[64];
	char Head_code[64];           /* HTTP/1.1 200 OK\r\n */
	char Content_type[64];
	char Set_cookie[128];
	char Connection[64];
	char Content_encoding[40];    /* "Content-Encoding: gzip\r\n" 或空 */
	char Vary[32];                /* "Vary: Accept-Encoding\r\n" 或空 */
	char *pbody;
	unsigned int body_size;
} response_t;

/* 构建结果：指向 malloc 的缓冲区 + 总字节数 */
typedef struct {
	char        *data;     /* 调用者负责 free */
	unsigned int size;
} res_buf_t;


#ifdef __cplusplus
extern "C" {
#endif

/* 初始化响应结构体（填充 Server / Date / Connection） */
void res_init(response_t *res);

/* 设置响应状态行，如 "200 OK"、"404 Not Found" */
void res_set_head(response_t *res, const char *code);

/* 设置 Content-Type */
void res_set_type(response_t *res, const char *type);

/* 设置 Set-Cookie */
void res_set_cookie(response_t *res, const char *name, const char *value);

/* 设置 body（指针，不拷贝） */
void res_set_body(response_t *res, char *body, unsigned int size);

/*
 * 将 response_t 组装为完整的 HTTP 响应缓冲区。
 * 返回 res_buf_t，调用者用完后 free(buf.data)。
 */
res_buf_t res_build(response_t *res);

/*
 * 便捷函数：快速构建常见响应，返回 res_buf_t。
 */
res_buf_t res_build_200(const char *body);
res_buf_t res_build_404(void);
res_buf_t res_build_403(void);

/* 设置 Connection 头："keep-alive" 或 "close" */
void res_set_connection(response_t *res, int keep_alive);

/*
 * 对已构建的 res_buf_t（header+body 整体缓冲区）执行 gzip 压缩并重组。
 * 仅当 accept_gzip != 0 且 MIME 可压缩时才压缩。
 * 成功压缩时原 buf->data 被 free 并替换为新缓冲区。
 * 失败/跳过时 buf 不变。
 */
void res_buf_gzip_compress(res_buf_t *buf, int accept_gzip, const char *mime);

#ifdef __cplusplus
}
#endif

#endif /* __RESPONSE_INCLUDE__ */