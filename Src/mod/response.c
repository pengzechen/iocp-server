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
 * response 模块（独立版）
 *
 * 只负责构建 HTTP 响应缓冲区，不做任何网络 I/O。
 */

#include "response.h"
#include "gzip.h"


/* 获取 HTTP 日期字符串 */
static void res_time_str(char *buf, size_t buflen)
{
	time_t now = time(NULL);
	struct tm *gmt = gmtime(&now);
	strftime(buf, buflen, "%a, %d %b %Y %H:%M:%S GMT", gmt);
}

/* 初始化 */
void res_init(response_t *res)
{
	memset(res, 0, sizeof(*res));

	snprintf(res->Server, sizeof(res->Server), "Server: DemoServer\r\n");

	char time_str[48] = {0};
	res_time_str(time_str, sizeof(time_str));
	snprintf(res->Date, sizeof(res->Date), "Date: %s\r\n", time_str);

	snprintf(res->Connection, sizeof(res->Connection), "Connection: keep-alive\r\n");
	res->Content_encoding[0] = '\0';
	res->Vary[0] = '\0';
}

/* 设置 Connection 头 */
void res_set_connection(response_t *res, int keep_alive)
{
	snprintf(res->Connection, sizeof(res->Connection),
			 "Connection: %s\r\n", keep_alive ? "keep-alive" : "close");
}

/* 设置状态行 */
void res_set_head(response_t *res, const char *code)
{
	snprintf(res->Head_code, sizeof(res->Head_code), "HTTP/1.1 %s\r\n", code);
}

/* 设置 Content-Type */
void res_set_type(response_t *res, const char *type)
{
	snprintf(res->Content_type, sizeof(res->Content_type),
			 "Content-Type: %s\r\n", type);
}

/* 设置 Set-Cookie */
void res_set_cookie(response_t *res, const char *name, const char *value)
{
	snprintf(res->Set_cookie, sizeof(res->Set_cookie),
			 "Set-Cookie: %s=%s\r\n", name, value);
}

/* 设置 body */
void res_set_body(response_t *res, char *body, unsigned int size)
{
	res->pbody = body;
	res->body_size = size;
}

/* 将 response_t 组装为 HTTP 响应 */
res_buf_t res_build(response_t *res)
{
	res_buf_t result = {NULL, 0};

	char *buf = (char *)malloc(RES_BUF_SIZE);
	if (!buf) return result;
	memset(buf, 0, RES_BUF_SIZE);

	/* 拼接响应头 */
	int off = 0;
	off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Head_code);
	off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Server);
	off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Date);
	if (res->Content_type[0])
		off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Content_type);
	if (res->Set_cookie[0])
		off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Set_cookie);
	off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Connection);

	if (res->Content_encoding[0])
		off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Content_encoding);
	if (res->Vary[0])
		off += snprintf(buf + off, RES_BUF_SIZE - off, "%s", res->Vary);

	/* Content-Length */
	off += snprintf(buf + off, RES_BUF_SIZE - off,
					"Content-Length: %u\r\n", res->body_size);

	/* 空行 */
	off += snprintf(buf + off, RES_BUF_SIZE - off, "\r\n");

	/* body */
	if (res->pbody && res->body_size > 0) {
		unsigned int copy = res->body_size;
		if (off + copy > RES_BUF_SIZE)
			copy = RES_BUF_SIZE - off;
		memcpy(buf + off, res->pbody, copy);
		off += copy;
	}

	result.data = buf;
	result.size = (unsigned int)off;
	return result;
}


/* 便捷：200 OK + text/html body */
res_buf_t res_build_200(const char *body)
{
	response_t res;
	res_init(&res);
	res_set_head(&res, "200 OK");
	res_set_type(&res, "text/html; charset=utf-8");
	res_set_body(&res, (char *)body, (unsigned int)strlen(body));
	return res_build(&res);
}

/* 便捷：404 Not Found */
res_buf_t res_build_404(void)
{
	static const char body[] = "<h1>Not Found</h1>";
	response_t res;
	res_init(&res);
	res_set_head(&res, "404 Not Found");
	res_set_type(&res, "text/html; charset=utf-8");
	res_set_body(&res, (char *)body, sizeof(body) - 1);
	return res_build(&res);
}

/* 便捷：403 Forbidden */
res_buf_t res_build_403(void)
{
	static const char body[] = "You are without permission";
	response_t res;
	res_init(&res);
	res_set_head(&res, "403 Forbidden");
	res_set_type(&res, "text/plain; charset=utf-8");
	res_set_body(&res, (char *)body, sizeof(body) - 1);
	return res_build(&res);
}


/*
 * res_buf_gzip_compress — 对已构建好的 res_buf_t 执行 gzip 压缩并重组。
 *
 * buf->data 格式："HTTP/1.1 ...headers...\r\n\r\nbody"
 * 函数定位 header/body 分界，对 body 部分压缩，重塑整个响应。
 */
void res_buf_gzip_compress(res_buf_t *buf, int accept_gzip, const char *mime)
{
    if (!buf || !buf->data || !accept_gzip) return;
    if (!gzip_mime_compressible(mime)) return;

    /* 定位 \r\n\r\n 分隔 header 和 body */
    char *sep = strstr(buf->data, "\r\n\r\n");
    if (!sep) return;
    int header_len = (int)(sep - buf->data) + 4;  /* 包含 \r\n\r\n */
    char *body_ptr  = buf->data + header_len;
    int  body_len   = (int)buf->size - header_len;
    if (body_len <= 0) return;

    /* 压缩 body */
    char  *gz_body  = NULL;
    size_t gz_len   = 0;
    if (gzip_compress(body_ptr, (size_t)body_len, &gz_body, &gz_len) != 0)
        return;  /* 压缩失败或不划算，保持原始数据 */

    /* 重塑 headers，按2个新字段， Content-Length 更新为压缩后大小 */
    /* 先提取旧 header 生成3 新群 */
    /* 简单方法：在 Content-Length 行前插入新 header，然后更改 Content-Length 値 */

    /* 找到 Content-Length: 的行，按行重建 header */
    /* 为表达简洁，我们用 snprintf 完整建新缓冲区 */

    /* 临时拷贝旧 header 并去除 Content-Length 行 */
    int   old_header_no_crlf = header_len - 2;  /* 去掉最后 \r\n */
    char *hdr_copy = (char *)malloc(old_header_no_crlf + 1);
    if (!hdr_copy) { free(gz_body); return; }
    memcpy(hdr_copy, buf->data, old_header_no_crlf);
    hdr_copy[old_header_no_crlf] = '\0';

    /* 删除 Content-Length 行 */
    char *cl_pos = strstr(hdr_copy, "Content-Length:");
    if (cl_pos) {
        char *end_of_cl = strstr(cl_pos, "\r\n");
        if (end_of_cl) {
            end_of_cl += 2;
            memmove(cl_pos, end_of_cl, strlen(end_of_cl) + 1);
        }
    }

    /* 组装新缓冲区：旧 header + 新字段 + Content-Length + \r\n\r\n + gz_body */
    char cl_buf[64];
    snprintf(cl_buf, sizeof(cl_buf), "Content-Length: %zu\r\n", gz_len);
    const char *enc_hdr  = "Content-Encoding: gzip\r\n";
    const char *vary_hdr = "Vary: Accept-Encoding\r\n";

    size_t new_hdr_len = strlen(hdr_copy)
                       + strlen(enc_hdr)
                       + strlen(vary_hdr)
                       + strlen(cl_buf)
                       + 2;  /* 尾\r\n */
    size_t new_total = new_hdr_len + gz_len;

    char *new_buf = (char *)malloc(new_total);
    if (!new_buf) { free(hdr_copy); free(gz_body); return; }

    char *p = new_buf;
    size_t n;
    n = strlen(hdr_copy); memcpy(p, hdr_copy, n); p += n;
    n = strlen(enc_hdr);  memcpy(p, enc_hdr,  n); p += n;
    n = strlen(vary_hdr); memcpy(p, vary_hdr, n); p += n;
    n = strlen(cl_buf);   memcpy(p, cl_buf,   n); p += n;
    memcpy(p, "\r\n", 2); p += 2;
    memcpy(p, gz_body, gz_len);

    free(buf->data);
    free(hdr_copy);
    free(gz_body);

    buf->data = new_buf;
    buf->size = (unsigned int)new_total;
}
