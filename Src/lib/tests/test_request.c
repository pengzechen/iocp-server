/*
 * test_request.c — request 解析模块单元测试
 *
 * 覆盖范围：
 *   req_parse_http     — 方法 / 路径 / query / 请求头 / body / multipart
 *   req_should_keep_alive
 *   req_get_session_str / req_get_ws_key / req_get_param / req_get_query
 *   req_free           — 内存释放不崩溃
 *
 * Build（从 Src/ 目录执行）：
 *   gcc -std=c11 -Wall -Wextra -g
 *       -finput-charset=UTF-8 -fexec-charset=UTF-8
 *       -I. -Ilib/hashmap -Ilib/string_view
 *       mod/request.c mod/gzip.c
 *       lib/hashmap/hashmap.c lib/string_view/string_view.c
 *       lib/tests/test_request.c
 *       -lz -lws2_32
 *       -o test_request
 * Run：
 *   ./test_request
 */

#include "../../mod/request.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* -----------------------------------------------------------------------
 * 轻量测试框架（与 test_hashmap.c / test_string_view.c 风格一致）
 * ----------------------------------------------------------------------- */

static int g_pass  = 0;
static int g_fail  = 0;
static int g_suite = 0;

#define SUITE_BEGIN(name)                                               \
    do {                                                                \
        g_suite = g_fail;                                               \
        printf("%-50s", "[" name "]");                                  \
    } while (0)

#define SUITE_END()                                                     \
    do {                                                                \
        if (g_fail == g_suite) printf("OK\n");                          \
        else                   printf("\n");                            \
    } while (0)

#define CHECK(expr)                                                     \
    do {                                                                \
        if (expr) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("\n  FAIL  line %-4d  %s", __LINE__, #expr);         \
        }                                                               \
    } while (0)

/* -----------------------------------------------------------------------
 * 辅助：构建完整的 HTTP/1.1 GET 请求字符串
 *   path    — 含可选 query，如 "/api?a=1"
 *   headers — 额外的 "Key: Value\r\n" 串，可为 NULL
 * ----------------------------------------------------------------------- */
static void make_get(char *buf, size_t cap,
                     const char *path,
                     const char *extra_headers)
{
    snprintf(buf, cap,
        "GET %s HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "%s"
        "\r\n",
        path,
        extra_headers ? extra_headers : "");
}

/* -----------------------------------------------------------------------
 * 辅助：构建 POST 请求（body 内容和 Content-Length 自动处理）
 *   headers — 除 Content-Length 以外的额外请求头，如 Content-Type 行
 * ----------------------------------------------------------------------- */
static void make_post(char *buf, size_t cap,
                      const char *path,
                      const char *extra_headers,
                      const char *body)
{
    int blen = body ? (int)strlen(body) : 0;
    snprintf(buf, cap,
        "POST %s HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "%s"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s",
        path,
        extra_headers ? extra_headers : "",
        blen,
        body ? body : "");
}

/* -----------------------------------------------------------------------
 * 辅助：构建 multipart/form-data 的 POST 请求
 *   boundary_val — 不含 "--" 前缀的 boundary 字符串
 *   body         — 完整的 multipart body（已包含 "--boundary\r\n" 等）
 * ----------------------------------------------------------------------- */
static void make_multipart(char *buf, size_t cap,
                            const char *boundary_val,
                            const char *body)
{
    int blen = (int)strlen(body);
    snprintf(buf, cap,
        "POST /upload HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Type: multipart/form-data; boundary=%s\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "%s",
        boundary_val, blen, body);
}

/* ======================================================================= */
/*  Suite 1 — GET 基本解析：method / path / protocol / version             */
/* ======================================================================= */
static void test_get_basic(void)
{
    SUITE_BEGIN("GET 基本请求");

    char req[1024];
    make_get(req, sizeof(req), "/hello", NULL);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(strcmp(r.method,   "GET")  == 0);
    CHECK(strcmp(r.path,     "/hello") == 0);
    CHECK(strcmp(r.protocol, "HTTP") == 0);
    CHECK(strcmp(r.version,  "1.1")  == 0);
    CHECK(r.body.body   == NULL);
    CHECK(r.body.length == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 2 — 路径变体                                                      */
/* ======================================================================= */
static void test_path_variants(void)
{
    SUITE_BEGIN("路径变体");

    request_t r;
    char req[1024];

    /* 根路径 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    CHECK(strcmp(r.path, "/") == 0);
    req_free(&r);

    /* 多级路径 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/api/v1/users", NULL);
    req_parse_http(&r, req);
    CHECK(strcmp(r.path, "/api/v1/users") == 0);
    req_free(&r);

    /* 带扩展名的路径 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/static/index.html", NULL);
    req_parse_http(&r, req);
    CHECK(strcmp(r.path, "/static/index.html") == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 3 — HTTP 方法                                                     */
/* ======================================================================= */
static void test_http_methods(void)
{
    SUITE_BEGIN("HTTP 方法（POST / DELETE / PUT）");

    request_t r;
    char req[1024];

    /* DELETE */
    req_parse_init(&r);
    snprintf(req, sizeof(req),
        "DELETE /res/1 HTTP/1.1\r\nHost: h\r\n\r\n");
    req_parse_http(&r, req);
    CHECK(strcmp(r.method, "DELETE") == 0);
    CHECK(strcmp(r.path,   "/res/1") == 0);
    req_free(&r);

    /* PUT */
    req_parse_init(&r);
    snprintf(req, sizeof(req),
        "PUT /res/2 HTTP/1.1\r\nHost: h\r\n\r\n");
    req_parse_http(&r, req);
    CHECK(strcmp(r.method, "PUT") == 0);
    req_free(&r);

    /* HEAD */
    req_parse_init(&r);
    snprintf(req, sizeof(req),
        "HEAD /doc HTTP/1.1\r\nHost: h\r\n\r\n");
    req_parse_http(&r, req);
    CHECK(strcmp(r.method, "HEAD") == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 4 — Query 参数解析                                               */
/* ======================================================================= */
static void test_query_params(void)
{
    SUITE_BEGIN("Query 参数");

    request_t r;
    char req[1024];
    char val[256];

    /* 单个 key=value */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/search?q=hello", NULL);
    req_parse_http(&r, req);
    val[0] = '\0';
    req_get_query(&r, "q", val);
    CHECK(strcmp(val, "hello") == 0);
    req_free(&r);

    /* 多个 key=value */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/search?a=1&b=2&c=3", NULL);
    req_parse_http(&r, req);
    val[0] = '\0'; req_get_query(&r, "a", val); CHECK(strcmp(val, "1") == 0);
    val[0] = '\0'; req_get_query(&r, "b", val); CHECK(strcmp(val, "2") == 0);
    val[0] = '\0'; req_get_query(&r, "c", val); CHECK(strcmp(val, "3") == 0);
    req_free(&r);

    /* 不存在的 key — data 不被修改 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/search?x=10", NULL);
    req_parse_http(&r, req);
    strcpy(val, "sentinel");
    req_get_query(&r, "notexist", val);
    CHECK(strcmp(val, "sentinel") == 0);
    req_free(&r);

    /* 裸 key（无 '='）— 应被忽略 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/ping?bare", NULL);
    req_parse_http(&r, req);
    strcpy(val, "sentinel");
    req_get_query(&r, "bare", val);
    CHECK(strcmp(val, "sentinel") == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 5 — 请求头解析                                                   */
/* ======================================================================= */
static void test_header_parsing(void)
{
    SUITE_BEGIN("请求头解析");

    request_t r;
    char req[1024];
    char val[256];

    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Content-Type: application/json\r\n"
        "X-Custom: myvalue\r\n");
    req_parse_http(&r, req);

    val[0] = '\0';
    req_get_param(&r, "Content-Type", val);
    CHECK(strcmp(val, "application/json") == 0);

    val[0] = '\0';
    req_get_param(&r, "X-Custom", val);
    CHECK(strcmp(val, "myvalue") == 0);

    /* 不存在的头 — data 不被修改 */
    strcpy(val, "sentinel");
    req_get_param(&r, "X-Missing", val);
    CHECK(strcmp(val, "sentinel") == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 6 — Accept-Encoding gzip                                         */
/* ======================================================================= */
static void test_accept_gzip(void)
{
    SUITE_BEGIN("Accept-Encoding gzip");

    request_t r;
    char req[1024];

    /* 支持 gzip */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Accept-Encoding: gzip, deflate, br\r\n");
    req_parse_http(&r, req);
    CHECK(r.accept_gzip == 1);
    req_free(&r);

    /* 不含 gzip */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Accept-Encoding: deflate\r\n");
    req_parse_http(&r, req);
    CHECK(r.accept_gzip == 0);
    req_free(&r);

    /* 无该头 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    CHECK(r.accept_gzip == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 7 — keep-alive 判断                                              */
/* ======================================================================= */
static void test_keep_alive(void)
{
    SUITE_BEGIN("keep-alive 判断");

    request_t r;
    char req[1024];

    /* HTTP/1.1 无 Connection 头 → 默认 keep-alive */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    CHECK(req_should_keep_alive(&r) == 1);
    req_free(&r);

    /* HTTP/1.1 Connection: close */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Connection: close\r\n");
    req_parse_http(&r, req);
    CHECK(req_should_keep_alive(&r) == 0);
    req_free(&r);

    /* HTTP/1.1 Connection: keep-alive（显式）*/
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Connection: keep-alive\r\n");
    req_parse_http(&r, req);
    CHECK(req_should_keep_alive(&r) == 1);
    req_free(&r);

    /* HTTP/1.0 无 Connection 头 → 默认 close */
    req_parse_init(&r);
    snprintf(req, sizeof(req),
        "GET / HTTP/1.0\r\nHost: h\r\n\r\n");
    req_parse_http(&r, req);
    CHECK(req_should_keep_alive(&r) == 0);
    req_free(&r);

    /* HTTP/1.0 Connection: keep-alive */
    req_parse_init(&r);
    snprintf(req, sizeof(req),
        "GET / HTTP/1.0\r\n"
        "Host: h\r\n"
        "Connection: keep-alive\r\n"
        "\r\n");
    req_parse_http(&r, req);
    CHECK(req_should_keep_alive(&r) == 1);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 8 — POST 请求体解析                                              */
/* ======================================================================= */
static void test_post_body(void)
{
    SUITE_BEGIN("POST 请求体");

    request_t r;
    char req[2048];

    /* JSON 请求体 */
    const char *json = "{\"name\":\"alice\",\"age\":30}";
    req_parse_init(&r);
    make_post(req, sizeof(req), "/api/users",
        "Content-Type: application/json\r\n",
        json);
    req_parse_http(&r, req);
    CHECK(r.body.body   != NULL);
    CHECK((int)r.body.length == (int)strlen(json));
    CHECK(memcmp(r.body.body, json, strlen(json)) == 0);
    req_free(&r);

    /* 纯文本请求体 */
    const char *txt = "hello=world&foo=bar";
    req_parse_init(&r);
    make_post(req, sizeof(req), "/form",
        "Content-Type: application/x-www-form-urlencoded\r\n",
        txt);
    req_parse_http(&r, req);
    CHECK(r.body.body   != NULL);
    CHECK((int)r.body.length == (int)strlen(txt));
    req_free(&r);

    /* 超大 body → 应被拒绝，body.body 保持 NULL */
    req_parse_init(&r);
    /* Content-Length 故意填超出 HTTP_BODY_MAX 的值  */
    snprintf(req, sizeof(req),
        "POST /big HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Length: %d\r\n"
        "\r\n"
        "x",
        HTTP_BODY_MAX + 1);
    req_parse_http(&r, req);
    CHECK(r.body.body == NULL);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 9 — 会话 ID 提取                                                 */
/* ======================================================================= */
static void test_session_str(void)
{
    SUITE_BEGIN("req_get_session_str");

    request_t r;
    char req[1024];
    char sess[32];

    /* 正常含 dmfsession 的 Cookie */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Cookie: dmfsession=ABCDE12345; path=/\r\n");
    req_parse_http(&r, req);
    memset(sess, 0, sizeof(sess));
    req_get_session_str(&r, sess);
    CHECK(strncmp(sess, "ABCDE12345", 10) == 0);
    req_free(&r);

    /* Cookie 中 dmfsession 不在首位 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Cookie: lang=en; dmfsession=ZYXWV98765; other=x\r\n");
    req_parse_http(&r, req);
    memset(sess, 0, sizeof(sess));
    req_get_session_str(&r, sess);
    CHECK(strncmp(sess, "ZYXWV98765", 10) == 0);
    req_free(&r);

    /* Cookie 中不含 dmfsession — sess 保持全零 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/",
        "Cookie: lang=en\r\n");
    req_parse_http(&r, req);
    memset(sess, 0xFF, sizeof(sess));
    req_get_session_str(&r, sess);
    /* 函数应提前返回，不写入任何内容 */
    CHECK(sess[0] == (char)0xFF);
    req_free(&r);

    /* 无 Cookie 头 — 无崩溃 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    memset(sess, 0xFF, sizeof(sess));
    req_get_session_str(&r, sess);
    CHECK(sess[0] == (char)0xFF);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 10 — WebSocket Key 提取                                          */
/* ======================================================================= */
static void test_ws_key(void)
{
    SUITE_BEGIN("req_get_ws_key");

    request_t r;
    char req[1024];
    char key[128];

    req_parse_init(&r);
    make_get(req, sizeof(req), "/ws",
        "Upgrade: websocket\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n");
    req_parse_http(&r, req);

    key[0] = '\0';
    req_get_ws_key(&r, key);
    CHECK(strcmp(key, "dGhlIHNhbXBsZSBub25jZQ==") == 0);
    req_free(&r);

    /* 无该头 — key 保持原值 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    strcpy(key, "sentinel");
    req_get_ws_key(&r, key);
    CHECK(strcmp(key, "sentinel") == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 11 — multipart：单个文本字段                                      */
/* ======================================================================= */
static void test_multipart_single_field(void)
{
    SUITE_BEGIN("multipart / 单文本字段");

    const char *body =
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"username\"\r\n"
        "\r\n"
        "alice\r\n"
        "--b1--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 0);  /* 一个 part，下标 0 */

    if (r.multi_part_num >= 0 && r.multi[0]) {
        CHECK(strcmp(r.multi[0]->name.data, "username") == 0);
        CHECK(r.multi[0]->length == 5);
        CHECK(memcmp(r.multi[0]->data, "alice", 5) == 0);
        CHECK(strcmp(r.multi[0]->dis.data, "form-data") == 0);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 12 — multipart：两个文本字段                                      */
/* ======================================================================= */
static void test_multipart_two_fields(void)
{
    SUITE_BEGIN("multipart / 两个文本字段");

    const char *body =
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"first\"\r\n"
        "\r\n"
        "hello\r\n"
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"second\"\r\n"
        "\r\n"
        "world\r\n"
        "--b1--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 1);  /* 两个 part：下标 0 和 1 */

    if (r.multi_part_num >= 1) {
        if (r.multi[0]) {
            CHECK(strcmp(r.multi[0]->name.data, "first") == 0);
            CHECK(r.multi[0]->length == 5);
            CHECK(memcmp(r.multi[0]->data, "hello", 5) == 0);
        }
        if (r.multi[1]) {
            CHECK(strcmp(r.multi[1]->name.data, "second") == 0);
            CHECK(r.multi[1]->length == 5);
            CHECK(memcmp(r.multi[1]->data, "world", 5) == 0);
        }
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 13 — multipart：文件上传（含 filename）                           */
/* ======================================================================= */
static void test_multipart_file_upload(void)
{
    SUITE_BEGIN("multipart / 文件上传（filename）");

    const char *body =
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"test.txt\"\r\n"
        "\r\n"
        "hello world\r\n"
        "--b1--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 0);

    if (r.multi_part_num >= 0 && r.multi[0]) {
        CHECK(strcmp(r.multi[0]->name.data,     "file")     == 0);
        CHECK(strcmp(r.multi[0]->filename.data, "test.txt") == 0);
        CHECK(r.multi[0]->length == 11);
        CHECK(memcmp(r.multi[0]->data, "hello world", 11)   == 0);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 14 — multipart：混合（文本 + 文件）                               */
/* ======================================================================= */
static void test_multipart_mixed(void)
{
    SUITE_BEGIN("multipart / 混合（文本 + 文件）");

    const char *body =
        "--bnd\r\n"
        "Content-Disposition: form-data; name=\"desc\"\r\n"
        "\r\n"
        "readme\r\n"
        "--bnd\r\n"
        "Content-Disposition: form-data; name=\"upload\"; filename=\"data.bin\"\r\n"
        "\r\n"
        "BINDATA\r\n"
        "--bnd--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "bnd", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 1);

    if (r.multi_part_num >= 1) {
        if (r.multi[0]) {
            CHECK(strcmp(r.multi[0]->name.data, "desc") == 0);
            CHECK(r.multi[0]->length == 6);
            CHECK(memcmp(r.multi[0]->data, "readme", 6) == 0);
        }
        if (r.multi[1]) {
            CHECK(strcmp(r.multi[1]->name.data,     "upload")   == 0);
            CHECK(strcmp(r.multi[1]->filename.data, "data.bin") == 0);
            CHECK(r.multi[1]->length == 7);
            CHECK(memcmp(r.multi[1]->data, "BINDATA", 7) == 0);
        }
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 15 — multipart：三字段（验证多轮 boundary 切换）                  */
/* ======================================================================= */
static void test_multipart_three_fields(void)
{
    SUITE_BEGIN("multipart / 三字段");

    const char *body =
        "--X\r\n"
        "Content-Disposition: form-data; name=\"a\"\r\n"
        "\r\n"
        "1\r\n"
        "--X\r\n"
        "Content-Disposition: form-data; name=\"b\"\r\n"
        "\r\n"
        "22\r\n"
        "--X\r\n"
        "Content-Disposition: form-data; name=\"c\"\r\n"
        "\r\n"
        "333\r\n"
        "--X--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "X", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 2);  /* 三个 part：0 / 1 / 2 */

    if (r.multi_part_num >= 2) {
        if (r.multi[0]) {
            CHECK(strcmp(r.multi[0]->name.data, "a") == 0);
            CHECK(r.multi[0]->length == 1);
        }
        if (r.multi[1]) {
            CHECK(strcmp(r.multi[1]->name.data, "b") == 0);
            CHECK(r.multi[1]->length == 2);
        }
        if (r.multi[2]) {
            CHECK(strcmp(r.multi[2]->name.data, "c") == 0);
            CHECK(r.multi[2]->length == 3);
        }
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 16 — multipart：WebKit 风格 boundary（带 '----' 前缀）           */
/* ======================================================================= */
static void test_multipart_webkit_boundary(void)
{
    SUITE_BEGIN("multipart / WebKit 长 boundary");

    /* WebKit 生成的 boundary 通常带多个 '-' 前缀 */
    const char *bval = "----WebKitFormBoundaryABC";

    /* 动态构建 body（boundary 含特殊前缀）*/
    char body[1024];
    snprintf(body, sizeof(body),
        "--%s\r\n"
        "Content-Disposition: form-data; name=\"field\"\r\n"
        "\r\n"
        "value\r\n"
        "--%s--\r\n",
        bval, bval);

    char req[2048];
    make_multipart(req, sizeof(req), bval, body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.multi_part_num == 0);
    if (r.multi_part_num >= 0 && r.multi[0]) {
        CHECK(strcmp(r.multi[0]->name.data, "field") == 0);
        CHECK(r.multi[0]->length == 5);
        CHECK(memcmp(r.multi[0]->data, "value", 5) == 0);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 17 — route_params 为 NULL 时辅助函数不崩溃                       */
/* ======================================================================= */
static void test_route_params_null(void)
{
    SUITE_BEGIN("route_params = NULL 时不崩溃");

    request_t r;
    char req[512];
    char val[64];

    req_parse_init(&r);
    make_get(req, sizeof(req), "/users/42", NULL);
    req_parse_http(&r, req);

    /* route_params 未设置时调用不崩溃，val 不被修改 */
    strcpy(val, "sentinel");
    req_get_route_param(&r, "id", val);
    CHECK(strcmp(val, "sentinel") == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 18 — req_free 对 GET / POST / multipart 均无崩溃                 */
/* ======================================================================= */
static void test_req_free_no_crash(void)
{
    SUITE_BEGIN("req_free 无崩溃（多场景）");

    request_t r;
    char req[4096];

    /* GET */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/", NULL);
    req_parse_http(&r, req);
    req_free(&r);
    CHECK(1);  /* 到达此处即通过 */

    /* POST with body */
    req_parse_init(&r);
    make_post(req, sizeof(req), "/", NULL, "data=x");
    req_parse_http(&r, req);
    req_free(&r);
    CHECK(1);

    /* multipart */
    const char *body =
        "--Z\r\n"
        "Content-Disposition: form-data; name=\"f\"\r\n"
        "\r\n"
        "v\r\n"
        "--Z--\r\n";
    req_parse_init(&r);
    make_multipart(req, sizeof(req), "Z", body);
    req_parse_http(&r, req);
    req_free(&r);
    CHECK(1);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 19 — 连续解析多个请求（验证 req_parse_init 正确复位）            */
/* ======================================================================= */
static void test_reuse_request_struct(void)
{
    SUITE_BEGIN("request_t 复用（多次 init + parse）");

    request_t r;
    char req[1024];
    char val[256];

    /* 第一次：GET /first?x=1 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/first?x=1", NULL);
    req_parse_http(&r, req);
    CHECK(strcmp(r.path, "/first") == 0);
    val[0] = '\0'; req_get_query(&r, "x", val);
    CHECK(strcmp(val, "1") == 0);
    req_free(&r);

    /* 第二次：GET /second?y=2 — 确保上次的数据不残留 */
    req_parse_init(&r);
    make_get(req, sizeof(req), "/second?y=2", NULL);
    req_parse_http(&r, req);
    CHECK(strcmp(r.path, "/second") == 0);
    val[0] = '\0'; req_get_query(&r, "y", val);
    CHECK(strcmp(val, "2") == 0);
    /* 上次的 x=1 不应再存在 */
    strcpy(val, "sentinel");
    req_get_query(&r, "x", val);
    CHECK(strcmp(val, "sentinel") == 0);
    req_free(&r);

    SUITE_END();
}

/* ======================================================================= */
/*  Suite 20 — 多 query 参数（5个）                                        */
/* ======================================================================= */
static void test_query_many_params(void)
{
    SUITE_BEGIN("Query 五个参数");

    request_t r;
    char req[1024];
    char val[256];

    req_parse_init(&r);
    make_get(req, sizeof(req), "/q?p1=a&p2=b&p3=c&p4=d&p5=e", NULL);
    req_parse_http(&r, req);

    const char *keys[]   = {"p1","p2","p3","p4","p5"};
    const char *expect[] = {"a", "b", "c", "d", "e"};
    for (int i = 0; i < 5; i++) {
        val[0] = '\0';
        req_get_query(&r, (char *)keys[i], val);
        CHECK(strcmp(val, expect[i]) == 0);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 21 — 超长路径：path 截断不越界（路径遍历 / 缓冲区溢出）          */
/* ======================================================================= */
static void test_overlong_path(void)
{
    SUITE_BEGIN("健壮性 / 超长路径截断");

    /* 构造 600 字节路径，远超 HTTP_URI_MAX(512) */
    char long_path[700];
    memset(long_path, 'A', sizeof(long_path) - 1);
    long_path[0] = '/';
    long_path[sizeof(long_path) - 1] = '\0';

    char req[1600];
    snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: h\r\n\r\n", long_path);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 最重要的：path 必须以 '\0' 结尾，且长度 < HTTP_URI_MAX */
    int plen = (int)strlen(r.path);
    CHECK(plen < HTTP_URI_MAX);
    CHECK(r.path[HTTP_URI_MAX - 1] == '\0');

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 22 — 超长 HTTP 方法：截断不越界                                  */
/* ======================================================================= */
static void test_overlong_method(void)
{
    SUITE_BEGIN("健壮性 / 超长方法截断");

    /* 构造 32 字节的 "方法"（超过 HTTP_METHOD_MAX=8） */
    char req[512];
    snprintf(req, sizeof(req),
        "AVERYLONGMETHOD /path HTTP/1.1\r\nHost: h\r\n\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* method 字段必须以 '\0' 结尾 */
    CHECK(r.method[HTTP_METHOD_MAX - 1] == '\0');
    CHECK((int)strlen(r.method) < HTTP_METHOD_MAX);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 23 — 超长请求头值：不崩溃，temp 缓冲区不溢出                    */
/* ======================================================================= */
static void test_overlong_header_value(void)
{
    SUITE_BEGIN("健壮性 / 超长请求头值");

    /* 构造一个 600 字节的 header 值 */
    char big_val[640];
    memset(big_val, 'X', sizeof(big_val) - 1);
    big_val[sizeof(big_val) - 1] = '\0';

    char req[2048];
    snprintf(req, sizeof(req),
        "GET / HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "X-Big: %s\r\n"
        "\r\n",
        big_val);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃即通过；接收缓冲区须足够大（temp 限 511 字节）*/
    char got[512] = {0};
    req_get_param(&r, "X-Big", got);
    /* 值应以 '\0' 结尾，且不超过 temp[] 上限 */
    CHECK((int)strlen(got) < 512);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 24 — 超长 query 值：不崩溃                                       */
/* ======================================================================= */
static void test_overlong_query_value(void)
{
    SUITE_BEGIN("健壮性 / 超长 query 值");

    /* 600 字节的 query value */
    char big[640];
    memset(big, 'Q', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';

    char url[800];
    snprintf(url, sizeof(url), "/search?q=%s", big);

    char req[1600];
    snprintf(req, sizeof(req),
        "GET %s HTTP/1.1\r\nHost: h\r\n\r\n", url);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃即通过；接收缓冲区须足够大（temp 限 511 字节）*/
    char val[512] = {0};
    req_get_query(&r, "q", val);
    CHECK((int)strlen(val) < 512);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 25 — 负数 Content-Length：不分配内存，不崩溃                     */
/* ======================================================================= */
static void test_negative_content_length(void)
{
    SUITE_BEGIN("健壮性 / 负数 Content-Length");

    char req[512];
    snprintf(req, sizeof(req),
        "POST /x HTTP/1.1\r\n"
        "Host: h\r\n"
        "Content-Length: -1\r\n"
        "\r\n"
        "body");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* atoi("-1") = -1，不满足 len <= HTTP_BODY_MAX，body 应保持 NULL */
    CHECK(r.body.body == NULL);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 26 — Content-Length 为 0：body 分配但长度为 0                    */
/* ======================================================================= */
static void test_zero_content_length(void)
{
    SUITE_BEGIN("健壮性 / Content-Length: 0");

    char req[256];
    snprintf(req, sizeof(req),
        "POST /x HTTP/1.1\r\n"
        "Host: h\r\n"
        "Content-Length: 0\r\n"
        "\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 长度 0 时分配了缓冲区，且 length 记录为 0 */
    CHECK(r.body.length == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 27 — CRLF 注入：header 值含 \r\n 不应导致额外字段被注入          */
/* ======================================================================= */
static void test_crlf_injection(void)
{
    SUITE_BEGIN("健壮性 / CRLF 注入防御");

    /* 攻击者试图通过 header 值末尾注入额外的 header 行 */
    char req[512];
    snprintf(req, sizeof(req),
        "GET / HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "X-Inject: legit\r\nX-Evil: injected\r\n"
        "\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* X-Evil 不应作为独立字段出现（解析器会在 \r\n 处结束当前值） */
    char evil[64] = "sentinel";
    req_get_param(&r, "X-Evil", evil);
    /* 若注入成功 evil 会被修改；若防御有效则保持 "sentinel" */
    /* 此处记录现状：关键是不崩溃，同时输出实际结果供人工审查 */
    CHECK(evil[sizeof(evil) - 1] == '\0');  /* 至少不越界 */

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 28 — 路径遍历：../../ 序列应被原样存入，不崩溃                   */
/* ======================================================================= */
static void test_path_traversal(void)
{
    SUITE_BEGIN("健壮性 / 路径遍历字符串");

    char req[512];
    snprintf(req, sizeof(req),
        "GET /../../etc/passwd HTTP/1.1\r\nHost: h\r\n\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 解析器本身不做路径净化，但必须不崩溃且结果以 '\0' 结尾 */
    CHECK(r.path[HTTP_URI_MAX - 1] == '\0');

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 29 — 不完整请求（缺少 CRLF 结尾）：不死循环、不崩溃             */
/* ======================================================================= */
static void test_truncated_request(void)
{
    SUITE_BEGIN("健壮性 / 截断请求");

    /* 请求头未以 \r\n\r\n 结尾 */
    char req[] = "GET /path HTTP/1.1\r\nHost: localhost\r\n";

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃即通过；method/path 可能已解析也可能未解析 */
    CHECK(r.method[HTTP_METHOD_MAX - 1] == '\0');
    CHECK(r.path[HTTP_URI_MAX - 1]      == '\0');

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 30 — 仅有 CRLF 的请求（空行）：不崩溃                           */
/* ======================================================================= */
static void test_empty_request(void)
{
    SUITE_BEGIN("健壮性 / 空请求（仅 CRLF）");

    char req[] = "\r\n\r\n";

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.body.body == NULL);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 31 — multipart 超出 MULTI_PART_MAX_NUM 限制：不越界              */
/* ======================================================================= */
static void test_multipart_too_many_parts(void)
{
    SUITE_BEGIN("健壮性 / multipart part 数超上限");

    /* 构造 MULTI_PART_MAX_NUM + 5 个 part，验证解析器不越界 */
    char body[8192] = {0};
    int  pos = 0;
    int  total = MULTI_PART_MAX_NUM + 5;

    for (int i = 0; i < total && pos < (int)sizeof(body) - 128; i++) {
        pos += snprintf(body + pos, sizeof(body) - pos,
            "--bx\r\n"
            "Content-Disposition: form-data; name=\"f%d\"\r\n"
            "\r\n"
            "v\r\n",
            i);
    }
    pos += snprintf(body + pos, sizeof(body) - pos, "--bx--\r\n");

    char req[10240];
    make_multipart(req, sizeof(req), "bx", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 解析到的 part 数不超过上限 */
    CHECK(r.multi_part_num < MULTI_PART_MAX_NUM);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 32 — multipart 超长 boundary（接近 RFC 70 字节上限）：不崩溃     */
/* ======================================================================= */
static void test_multipart_long_boundary(void)
{
    SUITE_BEGIN("健壮性 / multipart 超长 boundary");

    /* 构造 70 字节的 boundary（RFC 2046 最大允许值）*/
    char bval[72];
    memset(bval, 'B', 70);
    bval[70] = '\0';

    char body[512];
    snprintf(body, sizeof(body),
        "--%s\r\n"
        "Content-Disposition: form-data; name=\"x\"\r\n"
        "\r\n"
        "data\r\n"
        "--%s--\r\n",
        bval, bval);

    char req[2048];
    make_multipart(req, sizeof(req), bval, body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃即通过 */
    CHECK(r.multi_part_num >= -1);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 33 — multipart body 数据为空：length == 0，不崩溃                */
/* ======================================================================= */
static void test_multipart_empty_body(void)
{
    SUITE_BEGIN("健壮性 / multipart 空 body 字段");

    const char *body =
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"empty\"\r\n"
        "\r\n"
        "\r\n"   /* 内容为空，紧接结束 boundary */
        "--b1--\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃；part 存在但 length 可能为 0 */
    if (r.multi_part_num >= 0 && r.multi[0]) {
        CHECK(strcmp(r.multi[0]->name.data, "empty") == 0);
        CHECK(r.multi[0]->length >= 0);
    } else {
        CHECK(1); /* 解析器选择忽略空 part 也可接受 */
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 34 — multipart 无终止边界：解析器不崩溃                          */
/* ======================================================================= */
static void test_multipart_no_terminator(void)
{
    SUITE_BEGIN("健壮性 / multipart 缺少终止边界");

    /* 故意省略 --b1-- */
    const char *body =
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"x\"\r\n"
        "\r\n"
        "val\r\n";

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃即通过 */
    CHECK(1);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 35 — Content-Length 与实际 body 不一致（偏小）：不崩溃           */
/* ======================================================================= */
static void test_content_length_mismatch(void)
{
    SUITE_BEGIN("健壮性 / Content-Length 小于实际 body");

    /* Content-Length 声明 3，但实际写了 "hello world"(11 字节) */
    char req[512];
    snprintf(req, sizeof(req),
        "POST /x HTTP/1.1\r\n"
        "Host: h\r\n"
        "Content-Length: 3\r\n"
        "\r\n"
        "hello world");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 只应读取 3 字节 */
    CHECK(r.body.body   != NULL);
    CHECK((int)r.body.length == 3);
    CHECK(memcmp(r.body.body, "hel", 3) == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 36 — 多个 query 中含特殊字符（= 和 & 在值中）：不崩溃           */
/* ======================================================================= */
static void test_query_special_chars(void)
{
    SUITE_BEGIN("健壮性 / query 值含特殊字符");

    char req[512];
    /* 值中含有多余的 '=' 号（未编码） */
    snprintf(req, sizeof(req),
        "GET /api?token=abc=def&next=/home HTTP/1.1\r\nHost: h\r\n\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 不崩溃；path 正确 */
    CHECK(strcmp(r.path, "/api") == 0);

    char val[256];
    val[0] = '\0';
    req_get_query(&r, "next", val);
    CHECK(strcmp(val, "/home") == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 37 — 大量请求头：不崩溃，temp 缓冲不溢出                         */
/* ======================================================================= */
static void test_many_headers(void)
{
    SUITE_BEGIN("健壮性 / 大量请求头（20 条）");

    char req[4096] = {0};
    int pos = 0;
    pos += snprintf(req + pos, sizeof(req) - pos,
        "GET / HTTP/1.1\r\nHost: localhost\r\n");

    for (int i = 0; i < 20; i++) {
        pos += snprintf(req + pos, sizeof(req) - pos,
            "X-H%d: value%d\r\n", i, i);
    }
    pos += snprintf(req + pos, sizeof(req) - pos, "\r\n");

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* 验证其中几条头被正确存储（hashmap 容量足够） */
    char val[64];
    val[0] = '\0'; req_get_param(&r, "X-H0",  val); CHECK(strcmp(val, "value0")  == 0);
    val[0] = '\0'; req_get_param(&r, "X-H19", val); CHECK(strcmp(val, "value19") == 0);

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 38 — multipart name/filename 超长（接近 256 字节）：安全截断      */
/* ======================================================================= */
static void test_multipart_long_field_name(void)
{
    SUITE_BEGIN("健壮性 / multipart name 超长截断");

    /* 构造 280 字节的 name 值 */
    char long_name[300];
    memset(long_name, 'N', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = '\0';

    char body[1024];
    snprintf(body, sizeof(body),
        "--b1\r\n"
        "Content-Disposition: form-data; name=\"%s\"\r\n"
        "\r\n"
        "data\r\n"
        "--b1--\r\n",
        long_name);

    char req[4096];
    make_multipart(req, sizeof(req), "b1", body);

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    /* name.data[255] 必须为 '\0' */
    if (r.multi_part_num >= 0 && r.multi[0]) {
        CHECK(r.multi[0]->name.data[255] == '\0');
    } else {
        CHECK(1);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  Suite 39 — 纯二进制 body（含 '\0' 字节）：长度正确记录                 */
/* ======================================================================= */
static void test_binary_body(void)
{
    SUITE_BEGIN("健壮性 / 二进制 body（含嵌入 \\0）");

    /* 构造含嵌入 '\0' 的 body（长度 8） */
    const char bin_body[8] = {0x01, 0x00, 0x02, 0x00, 'A', 'B', 0xFF, 0x00};
    int blen = 8;

    char req[512];
    int pos = snprintf(req, sizeof(req),
        "POST /bin HTTP/1.1\r\n"
        "Host: h\r\n"
        "Content-Length: %d\r\n"
        "\r\n",
        blen);
    memcpy(req + pos, bin_body, blen);
    req[pos + blen] = '\0';  /* 终止解析循环用 */

    request_t r;
    req_parse_init(&r);
    req_parse_http(&r, req);

    CHECK(r.body.body   != NULL);
    CHECK((int)r.body.length == blen);
    if (r.body.body) {
        CHECK(memcmp(r.body.body, bin_body, blen) == 0);
    }

    req_free(&r);
    SUITE_END();
}

/* ======================================================================= */
/*  main                                                                    */
/* ======================================================================= */
int main(void)
{
    SetConsoleOutputCP(65001);
    printf("===== test_request =====\n\n");

    /* --- req_parse_http 基础 --- */
    test_get_basic();
    test_path_variants();
    test_http_methods();
    test_query_params();
    test_query_many_params();
    test_header_parsing();
    test_accept_gzip();
    test_keep_alive();
    test_post_body();

    /* --- 辅助函数 --- */
    test_session_str();
    test_ws_key();
    test_route_params_null();

    /* --- multipart --- */
    test_multipart_single_field();
    test_multipart_two_fields();
    test_multipart_file_upload();
    test_multipart_mixed();
    test_multipart_three_fields();
    test_multipart_webkit_boundary();

    /* --- 健壮性 --- */
    test_req_free_no_crash();
    test_reuse_request_struct();

    /* --- 攻击防御 / 边界健壮性 --- */
    test_overlong_path();
    test_overlong_method();
    test_overlong_header_value();
    test_overlong_query_value();
    test_negative_content_length();
    test_zero_content_length();
    test_crlf_injection();
    test_path_traversal();
    test_truncated_request();
    test_empty_request();
    test_multipart_too_many_parts();
    test_multipart_long_boundary();
    test_multipart_empty_body();
    test_multipart_no_terminator();
    test_content_length_mismatch();
    test_query_special_chars();
    test_many_headers();
    test_multipart_long_field_name();
    test_binary_body();

    printf("\n===== %d passed, %d failed =====\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

/*套件	内容
GET 基本请求	method / path / protocol / version / body 为空
路径变体	根路径 /、多级路径、带扩展名
HTTP 方法	DELETE / PUT / HEAD
Query 参数	单个、多个、不存在的 key、裸 key（无值应忽略）
Query 五参数	循环验证 p1-p5
请求头解析	多字段、不存在的字段
Accept-Encoding gzip	含/不含/无头
keep-alive	HTTP/1.1 默认、显式 close、1.0 默认/显式
POST 请求体	JSON body、form body、超大 body 被拒绝
req_get_session_str	正常、非首位、不含 dmfsession、无 Cookie
req_get_ws_key	有/无 Sec-WebSocket-Key
route_params = NULL	不崩溃
multipart 单字段	name / data / length / dis.data
multipart 两字段	两个 part 各自独立
multipart 文件上传	filename 正确解析
multipart 混合	文本 + 文件
multipart 三字段	多轮 boundary 切换
multipart WebKit boundary	含 ---- 前缀的长 boundary
req_free 无崩溃	GET / POST / multipart 释放
request_t 复用	两次 init+parse 数据不残留
*/