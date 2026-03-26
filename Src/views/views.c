/*
 * views.c — 测试 view 函数实现
 */

#include "views.h"
#include <windows.h>


/* GET / */
res_buf_t view_index(const request_t *req)
{
	(void)req;
	const char *html =
		"<html><head><title>IOCP Server</title></head>"
		"<body>"
		"<h1>Welcome to IOCP Server!</h1>"
		"<ul>"
		"<li><a href=\"/hello?name=World\">/hello?name=World</a></li>"
		"<li><a href=\"/about\">/about</a></li>"
		"<li><a href=\"/json\">/json</a></li>"
		"<li><a href=\"/login?user=Alice\">/login?user=Alice</a></li>"
		"<li><a href=\"/profile\">/profile</a></li>"
		"<li><a href=\"/logout\">/logout</a></li>"
		"<li><a href=\"/wstest\">/wstest (WebSocket echo)</a></li>"
		"<li><a href=\"/404test\">/404test (not found)</a></li>"
		"</ul>"
		"</body></html>";
	return res_build_200(html);
}


/* GET /hello — 从 query 参数取 name */
res_buf_t view_hello(const request_t *req)
{
	char name[256] = {0};
	req_get_query(req, "name", name);

	if (name[0] == '\0') {
		snprintf(name, sizeof(name), "Guest");
	}

	char body[1024];
	snprintf(body, sizeof(body),
			 "<html><body><h1>Hello, %s!</h1>"
			 "<p><a href=\"/\">Back</a></p>"
			 "</body></html>",
			 name);

	return res_build_200(body);
}


/* GET /about */
res_buf_t view_about(const request_t *req)
{
	(void)req;
	const char *html =
		"<html><body>"
		"<h1>About</h1>"
		"<p>Demo IOCP HTTP server with router + view architecture.</p>"
		"<p>Modules: log, request, response, router, hashmap, list.</p>"
		"<p><a href=\"/\">Back</a></p>"
		"</body></html>";
	return res_build_200(html);
}


/* GET /json — 返回 JSON 格式 */
res_buf_t view_json(const request_t *req)
{
	(void)req;
	const char *json_body = "{\"status\":\"ok\",\"server\":\"IOCP Demo\",\"version\":1}";

	response_t res;
	res_init(&res);
	res_set_head(&res, "200 OK");
	res_set_type(&res, "application/json; charset=utf-8");
	res_set_body(&res, (char *)json_body, (unsigned int)strlen(json_body));
	return res_build(&res);
}


/* GET /login?user=xxx — 创建 session，通过 Set-Cookie 返回 */
res_buf_t view_login(const request_t *req)
{
	char user[256] = {0};
	req_get_query(req, "user", user);

	if (user[0] == '\0') {
		return res_build_200(
			"<html><body>"
			"<h1>Login</h1>"
			"<p>Usage: <a href=\"/login?user=Alice\">/login?user=Alice</a></p>"
			"<p><a href=\"/\">Back</a></p>"
			"</body></html>");
	}

	/* 创建 session 并存入 user 名 */
	char session_id[SESSION_ID_LEN + 1] = {0};
	session_create(session_id, "user", user);

	/* 构建响应，带 Set-Cookie */
	char body[1024];
	snprintf(body, sizeof(body),
			 "<html><body>"
			 "<h1>Logged in!</h1>"
			 "<p>User: %s</p>"
			 "<p>Session ID: %s</p>"
			 "<p><a href=\"/profile\">/profile</a> | "
			 "<a href=\"/logout\">/logout</a> | "
			 "<a href=\"/\">Back</a></p>"
			 "</body></html>",
			 user, session_id);

	response_t res;
	res_init(&res);
	res_set_head(&res, "200 OK");
	res_set_type(&res, "text/html; charset=utf-8");
	res_set_cookie(&res, "dmfsession", session_id);
	res_set_body(&res, body, (unsigned int)strlen(body));
	return res_build(&res);
}


/* GET /profile — 从 Cookie 中读取 session，显示用户信息 */
res_buf_t view_profile(const request_t *req)
{
	const char *user = session_get_r(req, "user");

	if (!user) {
		return res_build_200(
			"<html><body>"
			"<h1>Profile</h1>"
			"<p>No active session. Please <a href=\"/login?user=Alice\">login</a> first.</p>"
			"<p><a href=\"/\">Back</a></p>"
			"</body></html>");
	}

	char body[1024];
	snprintf(body, sizeof(body),
			 "<html><body>"
			 "<h1>Profile</h1>"
			 "<p>Welcome back, <b>%s</b>!</p>"
			 "<p><a href=\"/logout\">/logout</a> | "
			 "<a href=\"/\">Back</a></p>"
			 "</body></html>",
			 user);

	return res_build_200(body);
}


/* GET /logout — 销毁 session */
res_buf_t view_logout(const request_t *req)
{
	char session_id[SESSION_ID_LEN + 16] = {0};
	req_get_session_str(req, session_id);

	if (session_id[0] != '\0') {
		session_destroy(session_id);
	}

	return res_build_200(
		"<html><body>"
		"<h1>Logged out</h1>"
		"<p>Session destroyed.</p>"
		"<p><a href=\"/\">Back</a> | "
		"<a href=\"/login?user=Alice\">Login again</a></p>"
		"</body></html>");
}


/* ==== WebSocket 测试 ==== */

/* GET /wstest — 返回带 JS WebSocket 客户端的 HTML 页面 */
res_buf_t view_ws_page(const request_t *req)
{
	(void)req;
	const char *html =
		"<html><head><title>WebSocket Test</title></head>\n"
		"<body>\n"
		"<h1>WebSocket Echo Test</h1>\n"
		"<div id='status' style='color:gray'>• Disconnected</div>\n"
		"<br>\n"
		"<input id='msg' type='text' placeholder='Type a message...' size='40'>\n"
		"<button onclick='doSend()'>Send</button>\n"
		"<button onclick='doClose()'>Close</button>\n"
		"<pre id='log' style='background:#f0f0f0;padding:10px;max-height:400px;overflow:auto'></pre>\n"
		"<p><a href='/'>Back to index</a></p>\n"
		"<script>\n"
		"var ws, log = document.getElementById('log'),\n"
		"    st  = document.getElementById('status');\n"
		"function addLog(s){ log.textContent += s + '\\n'; log.scrollTop = log.scrollHeight; }\n"
		"function connect(){\n"
		"  ws = new WebSocket('ws://' + location.host + '/ws');\n"
		"  ws.onopen    = function(){ st.textContent = '• Connected'; st.style.color='green'; addLog('[open]'); };\n"
		"  ws.onmessage = function(e){ addLog('< ' + e.data); };\n"
		"  ws.onclose   = function(){ st.textContent = '• Disconnected'; st.style.color='gray'; addLog('[closed]'); };\n"
		"  ws.onerror   = function(e){ addLog('[error] ' + e); };\n"
		"}\n"
		"function doSend(){\n"
		"  var m = document.getElementById('msg').value;\n"
		"  if(ws && ws.readyState===1){ ws.send(m); addLog('> ' + m); }\n"
		"}\n"
		"function doClose(){ if(ws) ws.close(); }\n"
		"connect();\n"
		"</script>\n"
		"</body></html>";
	return res_build_200(html);
}


/* WebSocket 回声处理器：将收到的消息加前缀后返回 */
void ws_echo_handler(const char *msg, size_t msg_len,
                     char **reply, size_t *reply_len)
{
	const char *prefix = "Echo: ";
	size_t plen = strlen(prefix);
	*reply_len = plen + msg_len;
	*reply = (char *)malloc(*reply_len + 1);
	if (*reply) {
		memcpy(*reply, prefix, plen);
		memcpy(*reply + plen, msg, msg_len);
		(*reply)[*reply_len] = '\0';
	}
}


/* ==== 中间件 ==== */

/* before: 请求日志——打印方法、路径、耗时估算用 */
mw_action_t mw_request_log(const request_t *req, res_buf_t *res)
{
	(void)res;
	SYSTEMTIME st;
	GetLocalTime(&st);
	printf("[%02d:%02d:%02d.%03d] %s %s\n",
		st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
		req->method, req->path);
	return MW_NEXT;
}

/* after: CORS——在响应头后添加 Access-Control 头 */
void mw_cors(const request_t *req, res_buf_t *res)
{
	(void)req;
	if (!res->data || res->size == 0) return;

	const char *cors_headers =
		"Access-Control-Allow-Origin: *\r\n"
		"Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
		"Access-Control-Allow-Headers: Content-Type, Authorization\r\n";

	size_t cors_len = strlen(cors_headers);

	/*
	 * 找到第一个 \r\n（状态行结束），在其后插入 CORS 头。
	 * HTTP/1.1 200 OK\r\n  <-- 插入点
	 * Access-Control-Allow-Origin: *\r\n
	 * ...原有头...
	 */
	char *crlf = strstr(res->data, "\r\n");
	if (!crlf) return;

	size_t insert_pos = (size_t)(crlf + 2 - res->data);
	size_t new_size = res->size + cors_len;
	char *new_data = (char *)malloc(new_size);
	if (!new_data) return;

	memcpy(new_data, res->data, insert_pos);
	memcpy(new_data + insert_pos, cors_headers, cors_len);
	memcpy(new_data + insert_pos + cors_len,
		res->data + insert_pos,
		res->size - insert_pos);

	free(res->data);
	res->data = new_data;
	res->size = (unsigned int)new_size;
}


/* 注册所有 view 和中间件到路由表 */
void views_register(void)
{
	router_add("GET",  "/",        view_index);
	router_add("GET",  "/hello",   view_hello);
	router_add("GET",  "/about",   view_about);
	router_add("GET",  "/json",    view_json);
	router_add("GET",  "/login",   view_login);
	router_add("GET",  "/profile", view_profile);
	router_add("GET",  "/logout",  view_logout);
	router_add("GET",  "/wstest",  view_ws_page);
	router_add("GET",  "/upload",  view_upload);
	router_add("POST", "/upload",  view_upload);   /* 同一函数处理 GET 表单和 POST 提交 */

	/* 异步数据库测试 */
	router_add("GET",  "/db",         view_db_page);
	router_add("GET",  "/db/init",    view_db_init);
	router_add("GET",  "/db/users",   view_db_users);
	router_add("GET",  "/db/insert",  view_db_insert);

	/* WebSocket 路由：/ws 路径绑定 echo handler */
	ws_route_add("/ws", ws_echo_handler);

	/* 中间件 */
	// mw_use(mw_request_log);      /* 全局 before: 请求日志 */
	mw_use_after(mw_cors);       /* 全局 after:  CORS 头 */

	printf("[SERVER: Info] %d views + %d ws routes + 2 middlewares registered.\n", 14, 1);
}
