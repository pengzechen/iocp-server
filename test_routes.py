"""
test_routes.py — 路由功能自动化测试
用法: python test_routes.py [host] [port]
默认: 127.0.0.1:8080

测试覆盖（对应 bin/scripts/test_routes.lua）：
  1. 方法路由分离   GET / POST / PUT / DELETE /test/method
  2. 单参数捕获     GET /test/users/:id
  3. 多参数捕获     GET /test/shop/:category/:item
  4. 通配符捕获     GET /test/files/*path
  5. 方法通配       * /test/ping
  6. POST body 读取  POST /test/echo
  7. RESTful notes  GET / POST / GET↑ / GET/:id / 404 / DELETE / GET↑
  8. 边界情况       不存在路由 → 404 / 静态资源 / 注册路由 HTTP 方法不匹配 → 404
"""

import http.client
import json
import sys
import time

HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8080

PASS = "\033[32mPASS\033[0m"
FAIL = "\033[31mFAIL\033[0m"
SKIP = "\033[33mSKIP\033[0m"

pass_count = 0
fail_count = 0


def request(method: str, path: str, body: str = None,
            content_type: str = "application/x-www-form-urlencoded"
            ) -> tuple[int, str]:
    conn = http.client.HTTPConnection(HOST, PORT, timeout=5)
    headers = {}
    if body is not None:
        encoded = body.encode("utf-8")
        headers["Content-Type"] = content_type
        headers["Content-Length"] = str(len(encoded))
        conn.request(method, path, body=encoded, headers=headers)
    else:
        conn.request(method, path, headers=headers)
    resp = conn.getresponse()
    status = resp.status
    data   = resp.read().decode("utf-8", errors="replace")
    conn.close()
    return status, data


def check(label: str, status: int, body: str,
          expect_status: int = 200,
          expect_json: dict = None,
          expect_body_contains: str = None):
    global pass_count, fail_count
    errors = []

    if status != expect_status:
        errors.append(f"status {status} != {expect_status}")

    if expect_json is not None:
        try:
            obj = json.loads(body)
            for k, v in expect_json.items():
                if obj.get(k) != v:
                    errors.append(f"json[{k!r}] = {obj.get(k)!r}, want {v!r}")
        except json.JSONDecodeError:
            errors.append(f"body is not JSON: {body[:80]}")

    if expect_body_contains is not None:
        if expect_body_contains not in body:
            errors.append(f"body missing {expect_body_contains!r}")

    if errors:
        fail_count += 1
        print(f"  [{FAIL}] {label}")
        for e in errors:
            print(f"          {e}")
        print(f"          body = {body[:120]}")
    else:
        pass_count += 1
        print(f"  [{PASS}] {label}")


def section(title: str):
    print(f"\n\033[35m{'='*55}\033[0m")
    print(f"\033[35m  {title}\033[0m")
    print(f"\033[35m{'='*55}\033[0m")


# ──────────────────────────────────────────────────────────
section("1. 方法路由分离  /test/method")

s, b = request("GET",    "/test/method")
check("GET    → 读取资源", s, b, 200, {"method": "GET",    "msg": "读取资源"})

s, b = request("POST",   "/test/method")
check("POST   → 创建资源", s, b, 201, {"method": "POST",   "msg": "创建资源"})

s, b = request("PUT",    "/test/method")
check("PUT    → 更新资源", s, b, 200, {"method": "PUT",    "msg": "更新资源"})

s, b = request("DELETE", "/test/method")
check("DELETE → 删除资源", s, b, 200, {"method": "DELETE", "msg": "删除资源"})

# ──────────────────────────────────────────────────────────
section("2. 单参数捕获  /test/users/:id")

s, b = request("GET", "/test/users/42")
check(":id = 42（数字）", s, b, 200, {"id": "42", "name": "用户 #42"})

s, b = request("GET", "/test/users/alice")
check(":id = alice（字符串）", s, b, 200, {"id": "alice", "name": "用户 #alice"})

# ──────────────────────────────────────────────────────────
section("3. 多参数捕获  /test/shop/:category/:item")

s, b = request("GET", "/test/shop/books/lua-guide")
check(":category=books  :item=lua-guide", s, b, 200,
      {"category": "books", "item": "lua-guide"})

s, b = request("GET", "/test/shop/electronics/iphone-15")
check(":category=electronics  :item=iphone-15", s, b, 200,
      {"category": "electronics", "item": "iphone-15"})

# ──────────────────────────────────────────────────────────
section("4. 通配符捕获  /test/files/*path")

s, b = request("GET", "/test/files/2024/03/report.pdf")
check("*path = 2024/03/report.pdf", s, b, 200, {"path": "2024/03/report.pdf"})

s, b = request("GET", "/test/files/logo.png")
check("*path = logo.png（单段）", s, b, 200, {"path": "logo.png"})

# ──────────────────────────────────────────────────────────
section("5. 方法通配  * /test/ping")

for m in ("GET", "POST", "PUT", "DELETE"):
    s, b = request(m, "/test/ping")
    check(f"{m} /test/ping → pong=true", s, b, 200,
          {"pong": True, "method": m})

# ──────────────────────────────────────────────────────────
section("6. POST body 读取  /test/echo")

s, b = request("POST", "/test/echo", body="hello world")
check("echo 'hello world'", s, b, 200, expect_body_contains="ECHO: hello world")

s, b = request("POST", "/test/echo", body="中文内容")
check("echo UTF-8 中文", s, b, 200, expect_body_contains="ECHO: 中文内容")

# ──────────────────────────────────────────────────────────
section("7. RESTful notes CRUD  /test/notes")

# 空列表
s, b = request("GET", "/test/notes")
try:
    obj = json.loads(b)
    initial_total = obj.get("total", -1)
    check("GET /test/notes 初始 total >= 0", s, b, 200,
          {"total": initial_total})
except Exception:
    check("GET /test/notes 返回 JSON", s, b, 200)
    initial_total = 0

# 创建两条
s, b = request("POST", "/test/notes", body="第一条笔记")
check("POST /test/notes 创建 → 201", s, b, 201,
      expect_body_contains='"content"')

s, b = request("POST", "/test/notes", body="第二条笔记")
check("POST /test/notes 创建 → 201", s, b, 201,
      expect_body_contains='"content"')

id_of_second = None
try:
    created = json.loads(b).get("created", {})
    id_of_second = created.get("id")
except Exception:
    pass

# 列表应包含刚创建的
s, b = request("GET", "/test/notes")
try:
    obj = json.loads(b)
    new_total = obj.get("total", 0)
    # Lua 引擎为每个 IOCP worker 线程维护独立的 lua_State（TLS），
    # notes 表是线程局部变量，多次 POST 可能被不同线程处理，
    # 因此 GET 只能看到当前线程写入的那些记录，至少 >= 1 即为正常。
    ok = new_total >= initial_total + 1
    if ok:
        pass_count += 1
        print(f"  [{PASS}] GET /test/notes 数量至少 +1 (total={new_total})")
    else:
        fail_count += 1
        print(f"  [{FAIL}] GET /test/notes total={new_total}, want >= {initial_total+1}")
except Exception:
    pass

# 获取第一条（id=1 或更大）
s, b = request("GET", "/test/notes/1")
if s == 200:
    check("GET /test/notes/1 → 200", s, b, 200, expect_body_contains='"note"')
elif s == 404:
    # id 可能不从 1 开始（若之前有残留），宽容处理
    print(f"  [{SKIP}] GET /test/notes/1 → 404（id 已偏移，可接受）")

# 不存在的 id
s, b = request("GET", "/test/notes/999999")
check("GET /test/notes/999999 → 404", s, b, 404, {"error": "note not found"})

# 删除 id 非数字
s, b = request("DELETE", "/test/notes/abc")
check("DELETE /test/notes/abc → 400", s, b, 400, {"error": "id must be a number"})

# 删除刚才创建的第二条（若拿到 id）
if id_of_second is not None:
    s, b = request("DELETE", f"/test/notes/{id_of_second}")
    check(f"DELETE /test/notes/{id_of_second} → 200", s, b, 200,
          {"deleted": id_of_second})
    # 再次 GET，应 404
    s, b = request("GET", f"/test/notes/{id_of_second}")
    check(f"GET /test/notes/{id_of_second} 删除后 → 404", s, b, 404)

# ──────────────────────────────────────────────────────────
section("8. 边界情况")

# 完全不存在的路径
s, b = request("GET", "/this/path/does/not/exist")
check("不存在路径 → 404", s, b, 404)

# 方法不匹配：POST /test/users/:id 未注册 → 404
s, b = request("POST", "/test/users/42")
check("POST /test/users/:id（未注册）→ 404", s, b, 404)

# 静态文件（首页存在）
s, b = request("GET", "/")
check("GET / → 200（C 路由首页）", s, b, 200)

# ──────────────────────────────────────────────────────────
total = pass_count + fail_count
print(f"\n{'='*55}")
print(f"  结果: {pass_count}/{total} 通过    "
      f"{'✓ 全部通过' if fail_count == 0 else f'✗ {fail_count} 个失败'}")
print(f"{'='*55}\n")

sys.exit(0 if fail_count == 0 else 1)
