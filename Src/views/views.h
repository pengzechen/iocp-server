/*
 * views.h — 测试 view 函数
 *
 * 每个 view_xxx 函数签名为 res_buf_t (*)(const request_t *)，
 * 可直接通过 router_add() 注册到路由表。
 */

#ifndef __VIEWS_INCLUDE__
#define __VIEWS_INCLUDE__

#include "../mod/router.h"
#include "../mod/session.h"
#include "../mod/ws.h"
#include "../mod/middleware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GET /              首页 */
res_buf_t view_index(const request_t *req);

/* GET /hello         带 query 参数的问候 */
res_buf_t view_hello(const request_t *req);

/* GET /about         关于页面 */
res_buf_t view_about(const request_t *req);

/* GET /json          返回 JSON */
res_buf_t view_json(const request_t *req);

/* GET /login?user=xxx  创建 session 并通过 Set-Cookie 返回 */
res_buf_t view_login(const request_t *req);

/* GET /profile        读取 session 中的 user 信息 */
res_buf_t view_profile(const request_t *req);

/* GET /logout         销毁 session */
res_buf_t view_logout(const request_t *req);

/* GET /wstest         WebSocket 测试页面（返回带 JS 的 HTML） */
res_buf_t view_ws_page(const request_t *req);

/* GET /upload   返回表单页面
 * POST /upload  接收文件，保存，返回 JSON
 * 路由器无 method 区分，内部按 req->method 分发 */
res_buf_t view_upload(const request_t *req);

/* WebSocket 回声处理函数（注册到 /ws 路径） */
void ws_echo_handler(const char *msg, size_t msg_len,
                     char **reply, size_t *reply_len);

/* ---- 异步数据库测试视图 ---- */

/* GET /db         测试首页 */
res_buf_t view_db_page(const request_t *req);

/* GET /db/init    同步建表 */
res_buf_t view_db_init(const request_t *req);

/* GET /db/users   异步查询用户列表 */
res_buf_t view_db_users(const request_t *req);

/* GET /db/insert?name=xx&email=xx  异步插入用户 */
res_buf_t view_db_insert(const request_t *req);

/* ---- 中间件 ---- */

/* before: 请求日志（全局） */
mw_action_t mw_request_log(const request_t *req, res_buf_t *res);

/* after: CORS 头注入（全局） */
void mw_cors(const request_t *req, res_buf_t *res);

/*
 * 将所有 view 注册到路由表。
 * 在 router_init() 之后调用。
 */
void views_register(void);

#ifdef __cplusplus
}
#endif

#endif /* __VIEWS_INCLUDE__ */
