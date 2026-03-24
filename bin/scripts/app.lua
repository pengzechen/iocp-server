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


-- ============================================
-- Blog API
-- ============================================

-- 简单 JSON 编码器（不依赖外部库）
local function json_str(s)
    return '"' .. tostring(s)
        :gsub('\\', '\\\\')
        :gsub('"',  '\\"')
        :gsub('\n', '\\n')
        :gsub('\r', '\\r')
        :gsub('\t', '\\t')
        .. '"'
end

local function json_encode(v)
    local t = type(v)
    if t == 'nil'     then return 'null'
    elseif t == 'boolean' then return v and 'true' or 'false'
    elseif t == 'number'  then return tostring(v)
    elseif t == 'string'  then return json_str(v)
    elseif t == 'table'   then
        if #v > 0 then
            local parts = {}
            for i = 1, #v do parts[i] = json_encode(v[i]) end
            return '[' .. table.concat(parts, ',') .. ']'
        else
            local parts = {}
            for k, val in pairs(v) do
                parts[#parts + 1] = json_str(tostring(k)) .. ':' .. json_encode(val)
            end
            return '{' .. table.concat(parts, ',') .. '}'
        end
    end
    return 'null'
end

-- 文章数据
require "posts"  -- 从 posts.lua 加载 POSTS 表

-- GET /blog/api/posts — 返回文章摘要列表
server.route("GET", "/blog/api/posts", function(req)
    local summaries = {}
    for i, p in ipairs(POSTS) do
        summaries[i] = {
            id        = p.id,
            title     = p.title,
            tag       = p.tag,
            date      = p.date,
            read_time = p.read_time,
            author    = p.author,
            excerpt   = p.excerpt,
        }
    end
    local body = json_encode({ posts = summaries })
    return {
        status       = 200,
        content_type = "application/json; charset=utf-8",
        body         = body,
    }
end)

-- GET /blog/api/post?id=N — 返回单篇文章（含 body）
server.route("GET", "/blog/api/post", function(req)
    local id = tonumber(req.query["id"] or "1") or 1
    for _, p in ipairs(POSTS) do
        if p.id == id then
            return {
                status       = 200,
                content_type = "application/json; charset=utf-8",
                body         = json_encode(p),
            }
        end
    end
    return {
        status       = 404,
        content_type = "application/json",
        body         = '{"error":"post not found"}',
    }
end)
