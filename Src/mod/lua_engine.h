/*
 * lua_engine — Lua 脚本引擎
 *
 * 启动时加载 script_dir 下所有 .lua 脚本，
 * 脚本通过 server.route / server.use / server.use_after 注册路由与中间件。
 *
 * 线程安全：全局 lua_State + CRITICAL_SECTION（IOCP 多线程安全）。
 */

#ifndef __LUA_ENGINE_INCLUDE__
#define __LUA_ENGINE_INCLUDE__

#include "request.h"
#include "response.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 Lua 引擎，加载 script_dir 下所有 .lua 文件 */
void lua_engine_init(const char *script_dir);

/* Lua 路由分发：匹配则返回响应，不匹配返回 {NULL,0} */
res_buf_t lua_route_dispatch(const request_t *req);

/* Lua before 中间件链，返回 true 表示短路 */
bool lua_mw_run_before(const request_t *req, res_buf_t *out);

/* Lua after 中间件链 */
void lua_mw_run_after(const request_t *req, res_buf_t *res);

/*
 * 热重载：原子递增世代计数器。
 * 每个 IOCP 工作线程在下一次处理请求时检测到世代变化，
 * 自动关闭旧 VM 并以新脚本重建，正在执行的请求不受影响。
 * 触发方式：Ctrl+Break
 */
void lua_engine_reload(void);

/* 释放 Lua 引擎 */
void lua_engine_free(void);

#ifdef __cplusplus
}
#endif

#endif /* __LUA_ENGINE_INCLUDE__ */
