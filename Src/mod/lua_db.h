/*
 * lua_db.h — Lua 侧数据库绑定
 *
 * 为 Lua 脚本提供 db.* API，支持同步和异步数据库操作。
 * 异步回调通过全局函数名标识（兼容 per-thread Lua VM 架构）。
 */

#ifndef __LUA_DB_INCLUDE__
#define __LUA_DB_INCLUDE__

#include "../lib/lua-5.5.0/lua.h"
#include "db.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 将 db.* 函数注册到 lua_State 的全局表 */
void lua_db_register(lua_State *L);

/*
 * DB 异步回调完成后，在 IOCP 线程上执行 Lua 回调。
 * 由 main2.c 的 DB_COMPLETION_KEY 分支调用。
 *
 * 参数：
 *   conn_handle  — PER_HANDLE_DATA*（可能为 NULL）
 *   after_write  — keep-alive 信息
 *   result       — 查询结果
 *   user_data    — lua_db_async_ctx_t*（含回调函数名）
 */
void lua_db_on_complete(void *conn_handle, int after_write,
                        db_result_t *result, void *user_data);

#ifdef __cplusplus
}
#endif

#endif /* __LUA_DB_INCLUDE__ */
