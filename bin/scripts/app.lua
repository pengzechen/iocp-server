-- ============================================
-- Blog API（数据库版）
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

-- ============================================
-- 数据库初始化 + 数据迁移（同步，脚本加载时执行）
-- ============================================

db.exec([[
    CREATE TABLE IF NOT EXISTS blog_posts (
        id        INTEGER PRIMARY KEY,
        title     TEXT NOT NULL,
        tag       TEXT DEFAULT '',
        date      TEXT DEFAULT '',
        read_time TEXT DEFAULT '',
        author    TEXT DEFAULT '',
        excerpt   TEXT DEFAULT '',
        body      TEXT DEFAULT ''
    );
]])

-- 从 posts.lua 迁移种子数据（仅在表为空时执行）
require "posts"

local count_result = db.query("SELECT COUNT(*) AS cnt FROM blog_posts")
local cnt = 0
if count_result.ok and #count_result.rows > 0 then
    cnt = tonumber(count_result.rows[1].cnt) or 0
end

if cnt == 0 and POSTS and #POSTS > 0 then
    for _, p in ipairs(POSTS) do
        db.exec("INSERT INTO blog_posts (id, title, tag, date, read_time, author, excerpt, body) VALUES ("
            .. p.id .. ", "
            .. "'" .. tostring(p.title):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.tag):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.date):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.read_time):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.author):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.excerpt):gsub("'", "''") .. "', "
            .. "'" .. tostring(p.body):gsub("'", "''") .. "'"
            .. ");")
    end
    print("[Blog] Seeded " .. #POSTS .. " posts into blog_posts table")
end

-- ============================================
-- 异步回调（全局函数名，兼容 per-thread VM）
-- ============================================

function on_blog_posts_list(result)
    if not result.ok then
        return { status = 500, content_type = "application/json; charset=utf-8",
                 body = json_encode({ error = result.errmsg or "query failed" }) }
    end
    -- rows 中每行: { id, title, tag, date, read_time, author, excerpt }
    -- id 从 SQLite 返回为字符串，前端做 parseInt 没问题
    local posts = {}
    for i, row in ipairs(result.rows) do
        posts[i] = {
            id        = tonumber(row.id) or 0,
            title     = row.title,
            tag       = row.tag,
            date      = row.date,
            read_time = row.read_time,
            author    = row.author,
            excerpt   = row.excerpt,
        }
    end
    return { status = 200, content_type = "application/json; charset=utf-8",
             body = json_encode({ posts = posts }) }
end

function on_blog_post_detail(result)
    if not result.ok then
        return { status = 500, content_type = "application/json; charset=utf-8",
                 body = json_encode({ error = result.errmsg or "query failed" }) }
    end
    if #result.rows == 0 then
        return { status = 404, content_type = "application/json",
                 body = '{"error":"post not found"}' }
    end
    local row = result.rows[1]
    local post = {
        id        = tonumber(row.id) or 0,
        title     = row.title,
        tag       = row.tag,
        date      = row.date,
        read_time = row.read_time,
        author    = row.author,
        excerpt   = row.excerpt,
        body      = row.body,
    }
    return { status = 200, content_type = "application/json; charset=utf-8",
             body = json_encode(post) }
end

-- ============================================
-- 路由
-- ============================================

-- GET /blog/api/posts — 返回文章摘要列表（异步）
server.route("GET", "/blog/api/posts", function(req)
    db.async_query(req,
        "SELECT id, title, tag, date, read_time, author, excerpt FROM blog_posts ORDER BY id ASC",
        "on_blog_posts_list")
    return "db_pending"
end)

-- GET /blog/api/post?id=N — 返回单篇文章含 body（异步）
server.route("GET", "/blog/api/post", function(req)
    local id = req.query["id"] or "1"
    db.async_query_params(req,
        "SELECT id, title, tag, date, read_time, author, excerpt, body FROM blog_posts WHERE id = ?",
        { id },
        "on_blog_post_detail")
    return "db_pending"
end)
