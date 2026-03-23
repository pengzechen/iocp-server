/*
 * middleware 模块
 *
 * 请求处理的前置/后置钩子链。
 *
 * before 中间件：在路由分发之前执行，可拦截请求（如鉴权、限速、CORS preflight）。
 *   - 返回 MW_NEXT  → 继续下一个中间件 / 路由分发
 *   - 返回 MW_DONE  → 短路，*res 作为最终响应
 *
 * after 中间件：在获得响应之后执行，可修改响应（如注入 CORS 头）。
 *
 * 注册时可指定路径前缀（NULL = 全局生效）。
 * 执行顺序：按注册顺序依次调用。
 */

#ifndef __MIDDLEWARE_INCLUDE__
#define __MIDDLEWARE_INCLUDE__

#include "request.h"
#include "response.h"
#include <stdbool.h>

#define MW_MAX_SLOTS 64   /* 最大中间件数量 */

typedef enum { MW_NEXT, MW_DONE } mw_action_t;

/*
 * before 中间件函数签名：
 *   req  — 已解析的 HTTP 请求
 *   res  — 输出：若返回 MW_DONE，调用者将 *res 作为最终响应发送
 */
typedef mw_action_t (*mw_before_fn)(const request_t *req, res_buf_t *res);

/*
 * after 中间件函数签名：
 *   req  — 已解析的 HTTP 请求
 *   res  — 路由/静态文件产出的响应，可就地修改
 */
typedef void (*mw_after_fn)(const request_t *req, res_buf_t *res);


#ifdef __cplusplus
extern "C" {
#endif

/* 初始化中间件模块 */
void mw_init(void);

/* 注册全局 before 中间件 */
void mw_use(mw_before_fn handler);

/* 注册路径前缀 before 中间件（prefix="api" 匹配 /api 和 /api/xxx） */
void mw_use_path(const char *prefix, mw_before_fn handler);

/* 注册全局 after 中间件 */
void mw_use_after(mw_after_fn handler);

/* 注册路径前缀 after 中间件 */
void mw_use_after_path(const char *prefix, mw_after_fn handler);

/*
 * 执行 before 链。
 * 返回 true  → 某个中间件已产出响应（*out 有效），应短路
 * 返回 false → 所有中间件放行，继续正常路由
 */
bool mw_run_before(const request_t *req, res_buf_t *out);

/*
 * 执行 after 链。
 * 在路由/静态文件/404 产出响应后调用，可就地修改 *res。
 */
void mw_run_after(const request_t *req, res_buf_t *res);

/* 释放中间件模块 */
void mw_free(void);

#ifdef __cplusplus
}
#endif

#endif /* __MIDDLEWARE_INCLUDE__ */
