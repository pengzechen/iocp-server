"""
py_server.py — 与 C IOCP 服务器 /blog/api/posts 逻辑完全等价的 Python HTTP 服务

依赖安装（二选一）:
  pip install fastapi uvicorn          # 推荐：async，性能最佳
  pip install flask                    # 备选：sync，开箱即用

默认使用 FastAPI；若未安装则自动回退到内置 http.server（线程模式）。

用法:
  cd bin
  python py_server.py                  # FastAPI on :8081
  python py_server.py --port 8081      # 指定端口
  python py_server.py --backend flask  # 强制 Flask
  python py_server.py --backend stdlib # 强制内置 stdlib

数据库路径: 与 config.lua 中 database.path = "./data.db" 保持一致，
           即脚本运行目录下的 data.db（请在 bin/ 目录下执行本脚本）。
"""

import argparse
import json
import os
import sqlite3
from urllib.parse import urlparse, parse_qs

DB_PATH = os.path.join(os.path.dirname(__file__), "data.db")

SQL = (
    "SELECT id, title, tag, date, read_time, author, excerpt "
    "FROM blog_posts ORDER BY id ASC"
)

SQL_SINGLE = (
    "SELECT id, title, tag, date, read_time, author, excerpt, body "
    "FROM blog_posts WHERE id = ?"
)


# ---------------------------------------------------------------
# 公共查询逻辑（同步，供 stdlib / Flask 后端直接调用）
# ---------------------------------------------------------------
def query_post(post_id: int):
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    try:
        cur = conn.execute(SQL_SINGLE, (post_id,))
        row = cur.fetchone()
        if row is None:
            return None
        return {
            "id":        int(row["id"]),
            "title":     row["title"],
            "tag":       row["tag"],
            "date":      row["date"],
            "read_time": row["read_time"],
            "author":    row["author"],
            "excerpt":   row["excerpt"],
            "body":      row["body"],
        }
    finally:
        conn.close()


def query_posts():
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    try:
        cur = conn.execute(SQL)
        rows = cur.fetchall()
        posts = [
            {
                "id":        int(r["id"]),
                "title":     r["title"],
                "tag":       r["tag"],
                "date":      r["date"],
                "read_time": r["read_time"],
                "author":    r["author"],
                "excerpt":   r["excerpt"],
            }
            for r in rows
        ]
        return {"posts": posts}
    finally:
        conn.close()


# ---------------------------------------------------------------
# 后端 A：FastAPI + uvicorn（异步，aiosqlite）
# ---------------------------------------------------------------
def run_fastapi(port: int):
    try:
        import aiosqlite
        from fastapi import FastAPI
        from fastapi.responses import JSONResponse
        import uvicorn

        app = FastAPI()

        @app.get("/blog/api/posts")
        async def posts():
            async with aiosqlite.connect(DB_PATH) as db:
                db.row_factory = aiosqlite.Row
                async with db.execute(SQL) as cur:
                    rows = await cur.fetchall()
            result = {
                "posts": [
                    {
                        "id":        int(r["id"]),
                        "title":     r["title"],
                        "tag":       r["tag"],
                        "date":      r["date"],
                        "read_time": r["read_time"],
                        "author":    r["author"],
                        "excerpt":   r["excerpt"],
                    }
                    for r in rows
                ]
            }
            return JSONResponse(result)

        @app.get("/blog/api/post")
        async def post(id: int = None):
            if id is None:
                return JSONResponse({"error": "missing id"}, status_code=400)
            async with aiosqlite.connect(DB_PATH) as db:
                db.row_factory = aiosqlite.Row
                async with db.execute(SQL_SINGLE, (id,)) as cur:
                    row = await cur.fetchone()
            if row is None:
                return JSONResponse({"error": "not found"}, status_code=404)
            result = {
                "id":        int(row["id"]),
                "title":     row["title"],
                "tag":       row["tag"],
                "date":      row["date"],
                "read_time": row["read_time"],
                "author":    row["author"],
                "excerpt":   row["excerpt"],
                "body":      row["body"],
            }
            return JSONResponse(result)

        print(f"[py_server] FastAPI+uvicorn  listening on :{port}")
        uvicorn.run(app, host="0.0.0.0", port=port, log_level="warning")

    except ImportError:
        print("[py_server] FastAPI/uvicorn/aiosqlite 未安装，降级到 FastAPI-sync 模式")
        run_fastapi_sync(port)


def run_fastapi_sync(port: int):
    """FastAPI 同步版（无 aiosqlite 依赖）"""
    try:
        from fastapi import FastAPI
        from fastapi.responses import JSONResponse
        import uvicorn

        app = FastAPI()

        @app.get("/blog/api/posts")
        def posts():
            return JSONResponse(query_posts())

        @app.get("/blog/api/post")
        def post(id: int = None):
            if id is None:
                return JSONResponse({"error": "missing id"}, status_code=400)
            data = query_post(id)
            if data is None:
                return JSONResponse({"error": "not found"}, status_code=404)
            return JSONResponse(data)

        print(f"[py_server] FastAPI(sync)+uvicorn  listening on :{port}")
        uvicorn.run(app, host="0.0.0.0", port=port, log_level="warning",
                    workers=1)
    except ImportError:
        print("[py_server] FastAPI/uvicorn 未安装，降级到 Flask 模式")
        run_flask(port)


# ---------------------------------------------------------------
# 后端 B：Flask（WSGI，线程池）
# ---------------------------------------------------------------
def run_flask(port: int):
    try:
        from flask import Flask, jsonify, request as flask_req

        app = Flask(__name__)

        @app.route("/blog/api/posts")
        def posts():
            return jsonify(query_posts())

        @app.route("/blog/api/post")
        def post():
            try:
                post_id = int(flask_req.args.get("id", ""))
            except (ValueError, TypeError):
                return jsonify({"error": "missing id"}), 400
            data = query_post(post_id)
            if data is None:
                return jsonify({"error": "not found"}), 404
            return jsonify(data)

        print(f"[py_server] Flask(threaded)  listening on :{port}")
        app.run(host="0.0.0.0", port=port, threaded=True, debug=False)

    except ImportError:
        print("[py_server] Flask 未安装，降级到内置 stdlib 模式")
        run_stdlib(port)


# ---------------------------------------------------------------
# 后端 C：内置 http.server（线程模式，零依赖）
# ---------------------------------------------------------------
def run_stdlib(port: int):
    import socketserver
    from http.server import BaseHTTPRequestHandler

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass  # 静默日志，减少 I/O 干扰压测

        def do_GET(self):
            parsed = urlparse(self.path)
            qs = parse_qs(parsed.query)

            def send_json(status, obj):
                body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            if parsed.path == "/blog/api/posts":
                try:
                    send_json(200, query_posts())
                except Exception as e:
                    send_json(500, {"error": str(e)})
            elif parsed.path == "/blog/api/post":
                ids = qs.get("id", [])
                if not ids:
                    send_json(400, {"error": "missing id"})
                    return
                try:
                    post_id = int(ids[0])
                except ValueError:
                    send_json(400, {"error": "missing id"})
                    return
                try:
                    data = query_post(post_id)
                    if data is None:
                        send_json(404, {"error": "not found"})
                    else:
                        send_json(200, data)
                except Exception as e:
                    send_json(500, {"error": str(e)})
            else:
                self.send_response(404)
                self.end_headers()

    class ThreadedServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
        daemon_threads = True
        allow_reuse_address = True

    print(f"[py_server] stdlib(threaded)  listening on :{port}")
    with ThreadedServer(("0.0.0.0", port), Handler) as srv:
        srv.serve_forever()


# ---------------------------------------------------------------
# 入口
# ---------------------------------------------------------------
BACKENDS = {
    "fastapi": run_fastapi,
    "flask":   run_flask,
    "stdlib":  run_stdlib,
}

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Python 等价服务 /blog/api/posts")
    parser.add_argument("--port",    type=int, default=8081, help="监听端口 (default: 8081)")
    parser.add_argument("--backend", choices=list(BACKENDS.keys()),
                        default="fastapi", help="HTTP 后端 (default: fastapi)")
    args = parser.parse_args()

    if not os.path.exists(DB_PATH):
        print(f"[py_server] 警告: 数据库文件不存在: {DB_PATH}")
        print("[py_server] 请先启动 C 服务器让其自动初始化数据库，或将 data.db 放到 bin/ 目录")

    BACKENDS[args.backend](args.port)
