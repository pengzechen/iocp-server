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
