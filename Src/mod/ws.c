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
 * WebSocket 模块（独立版）
 *
 * 内置 SHA-1 + Base64，不依赖 OpenSSL。
 * 所有函数均为纯数据变换，不含任何网络 I/O。
 */

#include "ws.h"
#include "../lib/hashmap/hashmap.h"


/* ==============================================================
 *  SHA-1（RFC 3174）最小实现
 * ============================================================== */

typedef struct {
    unsigned int  state[5];
    unsigned int  count[2];
    unsigned char buffer[64];
} SHA1_CTX;

#define SHA1_ROL(v,b) (((v)<<(b))|((v)>>(32-(b))))

static void sha1_transform(unsigned int st[5], const unsigned char buf[64])
{
    unsigned int a, b, c, d, e, w[80];

    for (int i = 0; i < 16; i++)
        w[i] = ((unsigned int)buf[i*4]<<24) |
               ((unsigned int)buf[i*4+1]<<16) |
               ((unsigned int)buf[i*4+2]<<8) |
               ((unsigned int)buf[i*4+3]);

    for (int i = 16; i < 80; i++)
        w[i] = SHA1_ROL(w[i-3]^w[i-8]^w[i-14]^w[i-16], 1);

    a = st[0]; b = st[1]; c = st[2]; d = st[3]; e = st[4];

    for (int i = 0; i < 80; i++) {
        unsigned int f, k;
        if      (i < 20) { f = (b&c)|((~b)&d);     k = 0x5A827999; }
        else if (i < 40) { f = b^c^d;               k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b&c)|(b&d)|(c&d);   k = 0x8F1BBCDC; }
        else              { f = b^c^d;               k = 0xCA62C1D6; }
        unsigned int t = SHA1_ROL(a,5) + f + e + k + w[i];
        e = d; d = c; c = SHA1_ROL(b,30); b = a; a = t;
    }

    st[0] += a; st[1] += b; st[2] += c; st[3] += d; st[4] += e;
}

static void sha1_init(SHA1_CTX *ctx)
{
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xEFCDAB89;
    ctx->state[2] = 0x98BADCFE;
    ctx->state[3] = 0x10325476;
    ctx->state[4] = 0xC3D2E1F0;
    ctx->count[0] = ctx->count[1] = 0;
}

static void sha1_update(SHA1_CTX *ctx, const unsigned char *data, size_t len)
{
    size_t i = 0;
    unsigned int j = (ctx->count[0] >> 3) & 63;

    if ((ctx->count[0] += (unsigned int)(len << 3)) < (unsigned int)(len << 3))
        ctx->count[1]++;
    ctx->count[1] += (unsigned int)(len >> 29);

    if (j + len >= 64) {
        memcpy(&ctx->buffer[j], data, 64 - j);
        sha1_transform(ctx->state, ctx->buffer);
        for (i = 64 - j; i + 63 < len; i += 64)
            sha1_transform(ctx->state, &data[i]);
        j = 0;
    }
    memcpy(&ctx->buffer[j], &data[i], len - i);
}

static void sha1_final(SHA1_CTX *ctx, unsigned char digest[20])
{
    unsigned char finalcount[8];
    for (int i = 0; i < 8; i++)
        finalcount[i] = (unsigned char)((ctx->count[(i >= 4)?0:1]
                         >> ((3 - (i & 3)) * 8)) & 255);

    unsigned char c = 0x80;
    sha1_update(ctx, &c, 1);
    while ((ctx->count[0] & 504) != 448) {
        c = 0;
        sha1_update(ctx, &c, 1);
    }
    sha1_update(ctx, finalcount, 8);

    for (int i = 0; i < 20; i++)
        digest[i] = (unsigned char)((ctx->state[i >> 2]
                     >> ((3 - (i & 3)) * 8)) & 255);
}


/* ==============================================================
 *  Base64 编码
 * ============================================================== */

static const char b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *base64_encode(const unsigned char *data, size_t len)
{
    size_t out_len = 4 * ((len + 2) / 3);
    char *out = (char *)malloc(out_len + 1);
    if (!out) return NULL;

    size_t j = 0;
    for (size_t i = 0; i < len; ) {
        unsigned int a = i < len ? data[i++] : 0;
        unsigned int b = i < len ? data[i++] : 0;
        unsigned int c = i < len ? data[i++] : 0;
        unsigned int triple = (a << 16) | (b << 8) | c;

        out[j++] = b64_table[(triple >> 18) & 0x3F];
        out[j++] = b64_table[(triple >> 12) & 0x3F];
        out[j++] = b64_table[(triple >> 6)  & 0x3F];
        out[j++] = b64_table[ triple        & 0x3F];
    }

    /* 补 padding */
    size_t mod = len % 3;
    if (mod == 1) { out[j-1] = '='; out[j-2] = '='; }
    else if (mod == 2) { out[j-1] = '='; }

    out[j] = '\0';
    return out;
}


/* ==============================================================
 *  WebSocket 握手
 * ============================================================== */

static const char WS_MAGIC[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

bool ws_is_upgrade(const request_t *req)
{
    char upgrade[64] = {0};
    req_get_param(req, "Upgrade", upgrade);
    /* 值不区分大小写 */
    return (_stricmp(upgrade, "websocket") == 0);
}

res_buf_t ws_build_accept(const char *client_key)
{
    /* Sec-WebSocket-Accept = Base64( SHA1( client_key + MAGIC ) ) */
    char concat[256];
    snprintf(concat, sizeof(concat), "%s%s", client_key, WS_MAGIC);

    SHA1_CTX ctx;
    unsigned char digest[20];
    sha1_init(&ctx);
    sha1_update(&ctx, (const unsigned char *)concat, strlen(concat));
    sha1_final(&ctx, digest);

    char *accept_val = base64_encode(digest, 20);

    /* 构建 101 响应 */
    char resp[512];
    int n = snprintf(resp, sizeof(resp),
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: %s\r\n"
        "\r\n", accept_val);

    free(accept_val);

    res_buf_t buf;
    buf.data = (char *)malloc(n);
    memcpy(buf.data, resp, n);
    buf.size = (unsigned int)n;
    return buf;
}


/* ==============================================================
 *  WebSocket 帧解析（客户端→服务端，带掩码）
 * ============================================================== */

int ws_parse_frame(const unsigned char *data, size_t data_len, ws_frame_t *out)
{
    if (data_len < 2) return -1;

    out->opcode = data[0] & 0x0F;
    unsigned char mask_bit = (data[1] >> 7) & 0x01;
    size_t payload_len = data[1] & 0x7F;

    size_t hdr = 2;
    if (payload_len == 126) {
        if (data_len < 4) return -1;
        payload_len = ((size_t)data[2] << 8) | data[3];
        hdr = 4;
    } else if (payload_len == 127) {
        if (data_len < 10) return -1;
        payload_len = 0;
        for (int i = 0; i < 8; i++)
            payload_len = (payload_len << 8) | data[2 + i];
        hdr = 10;
    }

    size_t total = hdr + (mask_bit ? 4 : 0) + payload_len;
    if (data_len < total) return -1;

    out->payload_len = payload_len;

    if (payload_len == 0) {
        out->payload = NULL;
        return 0;
    }

    out->payload = (unsigned char *)malloc(payload_len + 1);
    if (!out->payload) return -1;

    if (mask_bit) {
        const unsigned char *mask_key = data + hdr;
        const unsigned char *src      = data + hdr + 4;
        for (size_t i = 0; i < payload_len; i++)
            out->payload[i] = src[i] ^ mask_key[i & 3];
    } else {
        memcpy(out->payload, data + hdr, payload_len);
    }
    out->payload[payload_len] = '\0';  /* 方便文本使用 */
    return 0;
}


/* ==============================================================
 *  WebSocket 帧构建（服务端→客户端，无掩码）
 * ============================================================== */

static ws_buf_t ws_build_frame(unsigned char opcode, const unsigned char *payload, size_t len)
{
    ws_buf_t buf = {0};
    size_t hdr;

    if (len < 126)       hdr = 2;
    else if (len < 65536) hdr = 4;
    else                  hdr = 10;

    buf.data = (char *)malloc(hdr + len);
    if (!buf.data) return buf;

    unsigned char *p = (unsigned char *)buf.data;
    p[0] = 0x80 | (opcode & 0x0F);  /* FIN=1 + opcode */

    if (len < 126) {
        p[1] = (unsigned char)len;
    } else if (len < 65536) {
        p[1] = 126;
        p[2] = (unsigned char)(len >> 8);
        p[3] = (unsigned char)(len & 0xFF);
    } else {
        p[1] = 127;
        for (int i = 0; i < 8; i++)
            p[9 - i] = (unsigned char)(len >> (8 * i));
    }

    if (len > 0) memcpy(p + hdr, payload, len);
    buf.size = (unsigned int)(hdr + len);
    return buf;
}

ws_buf_t ws_build_text(const char *msg, size_t msg_len)
{
    return ws_build_frame(WS_OP_TEXT, (const unsigned char *)msg, msg_len);
}

ws_buf_t ws_build_close(void)
{
    return ws_build_frame(WS_OP_CLOSE, NULL, 0);
}

ws_buf_t ws_build_pong(const unsigned char *payload, size_t len)
{
    return ws_build_frame(WS_OP_PONG, payload, len);
}


/* ==============================================================
 *  WS 路由表（path → ws_handler_fn）
 * ============================================================== */

static hashmap_t *g_ws_routes = NULL;

void ws_route_init(void)
{
    if (!g_ws_routes)
        g_ws_routes = hm_new(hm_hash_str, hm_eq_str);
}

void ws_route_add(const char *path, ws_handler_fn handler)
{
    if (!g_ws_routes) return;
    hm_set(g_ws_routes, _strdup(path), (void *)handler);
}

ws_handler_fn ws_route_find(const char *path)
{
    if (!g_ws_routes) return NULL;
    return (ws_handler_fn)hm_get(g_ws_routes, path);
}