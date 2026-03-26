-- ============================================================
-- db_test.lua — Lua 侧异步数据库测试路由
--
-- 测试内容：
--   GET  /lua/db/init               — 同步建表
--   GET  /lua/db/users              — 异步查询全部用户
--   GET  /lua/db/insert?name=&email= — 异步参数化插入
--   GET  /lua/db/sync_query         — 同步查询（对比）
-- ============================================================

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

-- ============================================================
-- 辅助：快速构造 JSON 响应
-- ============================================================

local function json_ok(data)
    data.status = "ok"
    return { status = 200, content_type = "application/json; charset=utf-8",
             body = json_encode(data) }
end

local function json_err(result)
    return { status = 500, content_type = "application/json; charset=utf-8",
             body = json_encode({ status = "error", message = result.errmsg or "unknown" }) }
end

-- ============================================================
-- 全局回调函数（必须是全局，因为 per-thread VM 通过名字查找）
-- ============================================================

function on_lua_users_done(result)
    if not result.ok then return json_err(result) end
    return json_ok({ count = #result.rows, rows = result.rows })
end

function on_lua_insert_done(result)
    if not result.ok then return json_err(result) end
    return json_ok({ affected = result.affected })
end

-- ============================================================
-- 路由
-- ============================================================

-- GET /lua/db/init — 同步建表
server.route("GET", "/lua/db/init", function(req)
    local ok, err = db.exec(
        "CREATE TABLE IF NOT EXISTS users ("
        .. "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        .. "name TEXT NOT NULL,"
        .. "email TEXT DEFAULT ''"
        .. ");"
    )
    if ok then return json_ok({ message = "table users created" })
    else       return json_err({ errmsg = err }) end
end)

-- GET /lua/db/users — 异步查询
server.route("GET", "/lua/db/users", function(req)
    db.async_query(req, "SELECT id, name, email FROM users ORDER BY id DESC LIMIT 100",
                   "on_lua_users_done")
    return "db_pending"
end)

-- GET /lua/db/insert?name=xxx&email=xxx — 异步参数化插入
server.route("GET", "/lua/db/insert", function(req)
    local name  = req.query["name"]  or "anonymous"
    local email = req.query["email"] or ""
    db.async_query_params(req,
        "INSERT INTO users (name, email) VALUES (?, ?)",
        { name, email },
        "on_lua_insert_done")
    return "db_pending"
end)

-- GET /lua/db/sync_query — 同步查询（对比测试）
server.route("GET", "/lua/db/sync_query", function(req)
    local result = db.query("SELECT id, name, email FROM users ORDER BY id DESC LIMIT 100")
    if not result.ok then return json_err(result) end
    return json_ok({ count = #result.rows, rows = result.rows })
end)
