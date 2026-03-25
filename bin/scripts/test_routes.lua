-- ============================================================
-- test_routes.lua — 路由新功能测试用例
--
-- 测试内容：
--   1. HTTP 方法路由分离（GET / POST / PUT / DELETE）
--   2. 路径参数捕获 :param
--   3. 通配符捕获 *wildcard
--   4. 方法通配 *
--   5. 参数缺失容错
-- ============================================================

-- ---- 简易 JSON 工具 ----------------------------------------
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
    if t == 'nil'         then return 'null'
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

local function json_resp(data, status)
    return {
        status       = status or 200,
        content_type = "application/json; charset=utf-8",
        body         = json_encode(data),
    }
end

-- ============================================================
-- 1. 方法路由分离测试
--    分别访问以下路径，验证不同方法返回不同值：
--      GET    /test/method  → {"method":"GET",  "msg":"读取资源"}
--      POST   /test/method  → {"method":"POST", "msg":"创建资源"}
--      PUT    /test/method  → {"method":"PUT",  "msg":"更新资源"}
--      DELETE /test/method  → {"method":"DELETE","msg":"删除资源"}
-- ============================================================

server.route("GET", "/test/method", function(req)
    return json_resp({ method = "GET", msg = "读取资源" })
end)

server.route("POST", "/test/method", function(req)
    return json_resp({ method = "POST", msg = "创建资源" }, 201)
end)

server.route("PUT", "/test/method", function(req)
    return json_resp({ method = "PUT", msg = "更新资源" })
end)

server.route("DELETE", "/test/method", function(req)
    return json_resp({ method = "DELETE", msg = "删除资源" })
end)


-- ============================================================
-- 2. 单参数捕获 :param
--    GET /test/users/:id
--    访问 /test/users/42 → {"id":"42","name":"用户 #42"}
-- ============================================================

server.route("GET", "/test/users/:id", function(req)
    local id = req.route_params and req.route_params.id or "?"
    return json_resp({ id = id, name = "用户 #" .. id })
end)


-- ============================================================
-- 3. 多参数捕获
--    GET /test/shop/:category/:item
--    访问 /test/shop/books/lua-guide → {"category":"books","item":"lua-guide"}
-- ============================================================

server.route("GET", "/test/shop/:category/:item", function(req)
    local rp = req.route_params or {}
    return json_resp({
        category = rp.category or "?",
        item     = rp.item     or "?",
    })
end)


-- ============================================================
-- 4. 通配符捕获 *wildcard
--    GET /test/files/*path
--    访问 /test/files/2024/03/report.pdf
--      → {"path":"2024/03/report.pdf"}
-- ============================================================

server.route("GET", "/test/files/*path", function(req)
    local rp = req.route_params or {}
    return json_resp({ path = rp.path or "" })
end)


-- ============================================================
-- 5. 方法通配符 *
--    * /test/ping — 任意方法都响应
--    访问 GET/POST/DELETE /test/ping → {"pong":true,"method":"..."}
-- ============================================================

server.route("*", "/test/ping", function(req)
    return json_resp({ pong = true, method = req.method })
end)


-- ============================================================
-- 6. POST + body 读取
--    POST /test/echo — 将 body 原样返回
--    curl -X POST http://localhost:8080/test/echo -d "hello world"
-- ============================================================

server.route("POST", "/test/echo", function(req)
    local body = req.body or ""
    return {
        status       = 200,
        content_type = "text/plain; charset=utf-8",
        body         = "ECHO: " .. body,
    }
end)


-- ============================================================
-- 7. 综合：RESTful 风格 CRUD（内存存储，仅演示）
--    GET    /test/notes       — 列表
--    POST   /test/notes       — 创建
--    GET    /test/notes/:id   — 获取单条
--    DELETE /test/notes/:id   — 删除
--
-- 注意：Lua 引擎为每个 IOCP worker 线程维护独立的 lua_State。
-- 使用 server.store（C 侧全局线程安全 KV 存储）共享状态，
-- 确保跨线程请求读写同一个数据集合。
-- ============================================================

-- key 规范：
--   "notes:seq"   → 自增序号（字符串化整数）
--   "note:<id>"   → 笔记内容（纯文本）

server.route("GET", "/test/notes", function(req)
    local seq = tonumber(server.store.get("notes:seq")) or 0
    local list = {}
    for id = 1, seq do
        local content = server.store.get("note:" .. id)
        if content then
            list[#list + 1] = { id = id, content = content }
        end
    end
    return json_resp({ notes = list, total = #list })
end)

server.route("POST", "/test/notes", function(req)
    local id      = server.store.incr("notes:seq", 1)
    local content = req.body or ""
    server.store.set("note:" .. id, content)
    return json_resp({ created = { id = id, content = content } }, 201)
end)

server.route("GET", "/test/notes/:id", function(req)
    local rp = req.route_params or {}
    local id = tonumber(rp.id)
    if not id then
        return json_resp({ error = "id must be a number" }, 400)
    end
    local content = server.store.get("note:" .. id)
    if not content then
        return json_resp({ error = "note not found" }, 404)
    end
    return json_resp({ note = { id = id, content = content } })
end)

server.route("DELETE", "/test/notes/:id", function(req)
    local rp = req.route_params or {}
    local id = tonumber(rp.id)
    if not id then
        return json_resp({ error = "id must be a number" }, 400)
    end
    if not server.store.del("note:" .. id) then
        return json_resp({ error = "note not found" }, 404)
    end
    return json_resp({ deleted = id })
end)
