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

#ifndef __WS_INCLUDE__
#define __WS_INCLUDE__

/*
 * WebSocket 模块（独立版）
 *
 * 不依赖 OpenSSL，内置 SHA-1 + Base64。
 * 不做网络 I/O，只负责帧的编解码和握手响应的构建。
 * 调用者（IOCP）负责实际的收发。
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

#include "request.h"
#include "response.h"

/* WebSocket 帧操作码 */
#define WS_OP_CONTINUE 0x00
#define WS_OP_TEXT     0x01
#define WS_OP_BINARY   0x02
#define WS_OP_CLOSE    0x08
#define WS_OP_PING     0x09
#define WS_OP_PONG     0x0A

/* 解析后的帧 */
typedef struct {
    unsigned char  opcode;
    unsigned char *payload;       /* malloc 的缓冲区，调用者 free */
    size_t         payload_len;
} ws_frame_t;

/* 输出缓冲区（类似 res_buf_t） */
typedef struct {
    char        *data;            /* malloc，调用者 free */
    unsigned int size;
} ws_buf_t;

/*
 * WebSocket 消息处理回调。
 * msg/msg_len: 解析后的文本消息。
 * reply/reply_len: 回调设置回复内容（如果不需要回复，设 *reply=NULL）。
 * reply 指向的内存由回调 malloc，调用方负责 free。
 */
typedef void (*ws_handler_fn)(const char *msg, size_t msg_len,
                               char **reply, size_t *reply_len);


#ifdef __cplusplus
extern "C" {
#endif

/* 检查 HTTP 请求是否为 WebSocket 升级请求 */
bool ws_is_upgrade(const request_t *req);

/* 构建 101 Switching Protocols 握手响应 */
res_buf_t ws_build_accept(const char *client_key);

/*
 * 解析一个 WebSocket 帧。
 * 返回  0: 成功，out 已填充（调用者 free out->payload）
 * 返回 -1: 数据不完整或解析错误
 */
int ws_parse_frame(const unsigned char *data, size_t data_len, ws_frame_t *out);

/* 构建一个文本帧（服务端→客户端，无掩码） */
ws_buf_t ws_build_text(const char *msg, size_t msg_len);

/* 构建一个关闭帧 */
ws_buf_t ws_build_close(void);

/* 构建一个 Pong 帧（用给定的 payload） */
ws_buf_t ws_build_pong(const unsigned char *payload, size_t len);

/* ------ WS 路由 ------ */

/* 初始化 WS 路由表 */
void ws_route_init(void);

/* 注册 WS 路由：path → handler */
void ws_route_add(const char *path, ws_handler_fn handler);

/* 查找 WS 路由 */
ws_handler_fn ws_route_find(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* __WS_INCLUDE__ */