"""
bench_compare.py — C 纯字符串 vs C View vs Lua View 性能对比

用法:
  python bench_compare.py [并发数] [总请求数] [http|https]

默认: 64 并发，2000 请求/端点，http 端口 8080

测试端点:
  1) /json         — C 纯字符串返回 (最小开销, 无 query 解析)
  2) /hello?name=W — C View (query 解析 + snprintf 拼 HTML)
  3) /lua/json     — Lua View (JSON 返回, 最小 Lua 逻辑)
  4) /lua/hello?name=W — Lua View (query 解析 + 字符串拼接 HTML)

注意: 如果 scripts/app.lua 中注册了全局 before/after 中间件,
      那么 *所有* 请求 (含 C 路由) 都会经过 Lua MW 环节。
      若想测纯 C 性能，可临时注释掉 app.lua 中的 server.use / use_after。
"""

import ssl
import sys
import time
import statistics
from concurrent.futures import ThreadPoolExecutor, as_completed

# ---------- 配置 ----------
HOST        = "127.0.0.1"
CONCURRENCY = int(sys.argv[1]) if len(sys.argv) > 1 else 64
TOTAL       = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
SCHEME      = sys.argv[3].lower() if len(sys.argv) > 3 else "http"
PORT        = 8080 if SCHEME == "http" else 443

import http.client

_ssl_ctx = None
if SCHEME == "https":
    _ssl_ctx = ssl.create_default_context()
    _ssl_ctx.check_hostname = False
    _ssl_ctx.verify_mode    = ssl.CERT_NONE


ENDPOINTS = [
    ("C  纯字符串 (JSON)",  "GET", "/json",              None),
    ("C  View (HTML)",      "GET", "/hello?name=World",   None),
    ("Lua View (JSON)",     "GET", "/lua/json",           None),
    ("Lua View (HTML)",     "GET", "/lua/hello?name=World", None),
]


# ---------- 工具 ----------

def _connect():
    if SCHEME == "https":
        return http.client.HTTPSConnection(HOST, PORT, context=_ssl_ctx, timeout=10)
    return http.client.HTTPConnection(HOST, PORT, timeout=10)


def do_request(method, path):
    t0 = time.perf_counter()
    try:
        conn = _connect()
        conn.request(method, path)
        resp = conn.getresponse()
        resp.read()
        conn.close()
        return time.perf_counter() - t0, resp.status, None
    except Exception as e:
        return time.perf_counter() - t0, 0, str(e)


def do_request_keepalive(method, path, n_per_conn):
    """在同一连接上发送 n_per_conn 个请求（Keep-Alive），
    返回 (total_elapsed, list_of_ok, list_of_errors)"""
    latencies = []
    errors = []
    try:
        conn = _connect()
        for _ in range(n_per_conn):
            t0 = time.perf_counter()
            try:
                conn.request(method, path)
                resp = conn.getresponse()
                resp.read()
                elapsed = time.perf_counter() - t0
                latencies.append((elapsed, resp.status, None))
            except Exception as e:
                latencies.append((time.perf_counter() - t0, 0, str(e)))
                # 连接可能已断，重建
                try: conn.close()
                except: pass
                conn = _connect()
        conn.close()
    except Exception as e:
        errors.append(str(e))
    return latencies


# ---------- 单端点压测 ----------

def bench_endpoint(label, method, path, concurrency, total):
    latencies = []
    errors    = []
    ok_count  = 0

    wall_start = time.perf_counter()

    with ThreadPoolExecutor(max_workers=concurrency) as pool:
        futures = [pool.submit(do_request, method, path) for _ in range(total)]
        done = 0
        for f in as_completed(futures):
            elapsed, status, err = f.result()
            done += 1
            if err:
                errors.append(err)
            else:
                latencies.append(elapsed)
                if 200 <= status < 400:
                    ok_count += 1
            if done % (total // 4 or 1) == 0 or done == total:
                print(f"\r  [{label}] {done}/{total}", end="", flush=True)

    wall = time.perf_counter() - wall_start
    print()

    result = {
        "label":   label,
        "path":    path,
        "total":   total,
        "ok":      ok_count,
        "errors":  len(errors),
        "wall":    wall,
        "qps":     total / wall if wall > 0 else 0,
    }

    if latencies:
        latencies.sort()
        n = len(latencies)
        result["avg"] = statistics.mean(latencies) * 1000
        result["p50"] = latencies[int(n * 0.50)] * 1000
        result["p90"] = latencies[int(n * 0.90)] * 1000
        result["p99"] = latencies[min(int(n * 0.99), n - 1)] * 1000
    else:
        result["avg"] = result["p50"] = result["p90"] = result["p99"] = 0

    return result


def bench_endpoint_keepalive(label, method, path, concurrency, total):
    """Keep-Alive 模式：每个线程复用连接连续发请求"""
    n_per_conn = max(1, total // concurrency)
    actual_total = n_per_conn * concurrency

    latencies = []
    errors    = []
    ok_count  = 0

    wall_start = time.perf_counter()

    with ThreadPoolExecutor(max_workers=concurrency) as pool:
        futures = [pool.submit(do_request_keepalive, method, path, n_per_conn)
                   for _ in range(concurrency)]
        for f in as_completed(futures):
            results_list = f.result()
            for elapsed, status, err in results_list:
                if err:
                    errors.append(err)
                else:
                    latencies.append(elapsed)
                    if 200 <= status < 400:
                        ok_count += 1

    wall = time.perf_counter() - wall_start
    print(f"  [{label}] {len(latencies)+len(errors)}/{actual_total}")

    result = {
        "label":   label,
        "path":    path,
        "total":   actual_total,
        "ok":      ok_count,
        "errors":  len(errors),
        "wall":    wall,
        "qps":     actual_total / wall if wall > 0 else 0,
    }

    if latencies:
        latencies.sort()
        n = len(latencies)
        result["avg"] = statistics.mean(latencies) * 1000
        result["p50"] = latencies[int(n * 0.50)] * 1000
        result["p90"] = latencies[int(n * 0.90)] * 1000
        result["p99"] = latencies[min(int(n * 0.99), n - 1)] * 1000
    else:
        result["avg"] = result["p50"] = result["p90"] = result["p99"] = 0

    return result


# ---------- 串行基线 ----------

def serial_baseline(method, path, n=20):
    times = []
    for _ in range(n):
        t0 = time.perf_counter()
        try:
            conn = _connect()
            conn.request(method, path)
            resp = conn.getresponse()
            resp.read()
            conn.close()
            times.append((time.perf_counter() - t0) * 1000)
        except Exception:
            pass
    if times:
        return min(times), statistics.mean(times), max(times)
    return 0, 0, 0


# ---------- 汇总输出 ----------

SEP = "=" * 78

def print_table(results, baselines):
    print(f"\n{SEP}")
    print(f"  性能对比  |  {SCHEME.upper()} {HOST}:{PORT}")
    print(f"  并发={CONCURRENCY}  每端点={TOTAL}请求")
    print(SEP)

    # 串行基线
    print(f"\n{'─'*78}")
    print(f"  {'端点':<28s} {'min':>7s} {'avg':>7s} {'max':>7s}   (串行 {len(baselines[0]) if baselines else 0} 次)")
    print(f"{'─'*78}")
    for label, bl in baselines:
        mn, av, mx = bl
        print(f"  {label:<28s} {mn:>6.1f}ms {av:>6.1f}ms {mx:>6.1f}ms")

    # 并发压测
    print(f"\n{'─'*78}")
    hdr = f"  {'端点':<28s} {'QPS':>8s} {'avg':>7s} {'p50':>7s} {'p90':>7s} {'p99':>7s} {'ok':>6s}"
    print(hdr)
    print(f"{'─'*78}")

    best_qps = max(r["qps"] for r in results) if results else 1

    for r in results:
        bar_len = int(20 * r["qps"] / best_qps) if best_qps > 0 else 0
        bar = "█" * bar_len
        print(
            f"  {r['label']:<28s}"
            f" {r['qps']:>7.0f}"
            f" {r['avg']:>6.1f}ms"
            f" {r['p50']:>6.1f}ms"
            f" {r['p90']:>6.1f}ms"
            f" {r['p99']:>6.1f}ms"
            f" {r['ok']:>5d}"
        )
        print(f"  {'':28s} {bar}")

    # 性能比率
    if len(results) >= 2:
        base_qps = results[0]["qps"]
        print(f"\n{'─'*78}")
        print(f"  相对性能 (以 {results[0]['label']} 为基准 1.00x):")
        for r in results:
            ratio = r["qps"] / base_qps if base_qps > 0 else 0
            print(f"    {r['label']:<28s}  {ratio:.2f}x")

    print(f"\n{SEP}\n")


# ---------- main ----------

def main():
    print(f"\n{SEP}")
    print(f"  HTTP 性能对比: C 字符串 vs C View vs Lua View")
    print(f"  {SCHEME.upper()} {HOST}:{PORT}  并发={CONCURRENCY}  每端点={TOTAL}请求")
    print(SEP)

    # 预热
    print("\n[*] 预热连接...")
    for _, method, path, _ in ENDPOINTS:
        for _ in range(5):
            do_request(method, path)

    # 串行基线
    print("[*] 串行基线测试...")
    baselines = []
    for label, method, path, _ in ENDPOINTS:
        bl = serial_baseline(method, path)
        baselines.append((label, bl))

    # 并发压测 (短连接)
    print(f"[*] 并发压测 — 短连接 (并发={CONCURRENCY}, 每端点={TOTAL})...\n")
    results = []
    for label, method, path, _ in ENDPOINTS:
        r = bench_endpoint(label, method, path, CONCURRENCY, TOTAL)
        results.append(r)

    # 并发压测 (Keep-Alive)
    print(f"\n[*] 并发压测 — Keep-Alive (并发={CONCURRENCY}, 每端点={TOTAL})...\n")
    results_ka = []
    for label, method, path, _ in ENDPOINTS:
        r = bench_endpoint_keepalive(f"{label} [KA]", method, path, CONCURRENCY, TOTAL)
        results_ka.append(r)

    # 汇总
    print_table(results + results_ka, baselines)


if __name__ == "__main__":
    main()
