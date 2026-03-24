--[[
    app.lua — 示例 Lua 脚本

    展示如何用 Lua 注册路由、before/after 中间件。
    服务器启动时自动加载 scripts/ 下所有 .lua 文件。
]]

-- ============================================
-- 路由（View 函数）
-- ============================================

-- GET /lua/hello?name=World
server.route("GET", "/lua/hello", function(req)
    local name = req.query["name"] or "Lua User"
    return {
        status = 200,
        content_type = "text/html; charset=utf-8",
        body = "<h1>Hello, " .. name .. "!</h1>"
             .. "<p>This page is served by Lua 5.5!</p>"
             .. '<p><a href="/">Back</a></p>'
    }
end)

-- GET /lua/json — 返回 JSON
server.route("GET", "/lua/json", function(req)
    return {
        status = 200,
        content_type = "application/json",
        body = '{"source":"lua","message":"Hello from Lua!"}'
    }
end)

-- POST /lua/echo — 回显请求体
server.route("POST", "/lua/echo", function(req)
    return {
        status = 200,
        content_type = "text/plain",
        body = "You sent: " .. req.body
    }
end)

-- 通配方法：任意 HTTP 方法都匹配
server.route("*", "/lua/any", function(req)
    return "Method was: " .. req.method
end)


-- ============================================
-- Before 中间件
-- ============================================

-- 全局：Lua 请求日志
server.use(function(req)
    -- print(string.format("[Lua MW] %s %s", req.method, req.path))
    return "next"
end)

-- 前缀示例：/lua/admin 下的请求需要鉴权
server.use_path("/lua/admin", function(req)
    local token = req.headers["Authorization"]
    if not token then
        return {
            status = 401,
            content_type = "application/json",
            body = '{"error":"unauthorized"}'
        }
    end
    return "next"
end)


-- ============================================
-- After 中间件
-- ============================================

-- 全局：注入 X-Powered-By 响应头
server.use_after(function(req, raw_response)
    local pos = raw_response:find("\r\n")
    if pos then
        return raw_response:sub(1, pos + 1)
            .. "X-Powered-By: Lua/5.5\r\n"
            .. raw_response:sub(pos + 2)
    end
end)
