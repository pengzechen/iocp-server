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
