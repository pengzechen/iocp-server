"""
bench_posts.py — /blog/api/posts 接口压测对比
  C IOCP 服务器 (port 8080)  vs  Python 服务器 (port 8081)

用法:
  python bench_posts.py                        # 默认: 64 并发 1000 请求
  python bench_posts.py 128 3000               # 128 并发 3000 请求
  python bench_posts.py 64 1000 --keepalive    # Keep-Alive 模式（每连接多请求）
  python bench_posts.py 64 1000 --only c       # 只测 C 服务器
  python bench_posts.py 64 1000 --only python  # 只测 Python 服务器

依赖: Python 标准库（无需安装第三方包）
"""

import argparse
import http.client
import json
import statistics
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed

# ---------------------------------------------------------------
# 配置
# ---------------------------------------------------------------
HOST = "127.0.0.1"
PATH        = "/blog/api/posts"
PATH_SINGLE = "/blog/api/post?id=8"

SERVERS = {
    "C IOCP":  8080,
    "Python":  8081,
}


# ---------------------------------------------------------------
# 单次请求（新建连接）
# ---------------------------------------------------------------
def _do_once(host, port, path):
    t0 = time.perf_counter()
    try:
        conn = http.client.HTTPConnection(host, port, timeout=10)
        conn.request("GET", path, headers={"Connection": "close"})
        resp = conn.getresponse()
        body = resp.read()
        conn.close()
        elapsed = time.perf_counter() - t0
        return elapsed, resp.status, None, len(body)
    except Exception as e:
        return time.perf_counter() - t0, 0, str(e), 0


# ---------------------------------------------------------------
# Keep-Alive 模式：一条连接发 n_per_conn 个请求
# ---------------------------------------------------------------
def _do_keepalive(host, port, path, n_per_conn):
    latencies = []
    errors = []
    body_size = 0
    try:
        conn = http.client.HTTPConnection(host, port, timeout=10)
        for _ in range(n_per_conn):
            t0 = time.perf_counter()
            try:
                conn.request("GET", path, headers={"Connection": "keep-alive"})
                resp = conn.getresponse()
                body = resp.read()
                latencies.append(time.perf_counter() - t0)
                body_size = len(body)
                if resp.status != 200:
                    errors.append(f"HTTP {resp.status}")
            except Exception as e:
                errors.append(str(e))
                latencies.append(time.perf_counter() - t0)
                break
        conn.close()
    except Exception as e:
        errors.append(str(e))
    return latencies, errors, body_size


# ---------------------------------------------------------------
# 验证响应内容
# ---------------------------------------------------------------
def verify_response(host, port, path=PATH):
    try:
        conn = http.client.HTTPConnection(host, port, timeout=5)
        conn.request("GET", path)
        resp = conn.getresponse()
        body = resp.read().decode("utf-8")
        conn.close()
        if resp.status != 200:
            return False, f"HTTP {resp.status}"
        data = json.loads(body)
        if path.startswith("/blog/api/post?"):
            if "id" not in data:
                return False, "响应缺少 'id' 字段"
            return True, f"OK — id={data['id']}  {len(body)} 字节"
        else:
            if "posts" not in data:
                return False, "响应缺少 'posts' 字段"
            return True, f"OK — {len(data['posts'])} 条记录，{len(body)} 字节"
    except Exception as e:
        return False, str(e)


# ---------------------------------------------------------------
# 核心压测函数
# ---------------------------------------------------------------
def bench(label, port, concurrency, total, keepalive, path=PATH):
    latencies = []
    errors = []
    status_ok = 0
    body_len = 0

    wall_start = time.perf_counter()

    if keepalive:
        # Keep-Alive: 每个线程复用一条连接
        n_per_conn = max(1, total // concurrency)
        actual_total = n_per_conn * concurrency

        with ThreadPoolExecutor(max_workers=concurrency) as pool:
            futs = [
                pool.submit(_do_keepalive, HOST, port, path, n_per_conn)
                for _ in range(concurrency)
            ]
            for f in as_completed(futs):
                lats, errs, blen = f.result()
                latencies.extend(lats)
                errors.extend(errs)
                status_ok += len(lats) - len(errs)
                body_len = blen
    else:
        # 短连接：每请求新建 TCP 连接
        actual_total = total
        with ThreadPoolExecutor(max_workers=concurrency) as pool:
            futs = [
                pool.submit(_do_once, HOST, port, path)
                for _ in range(total)
            ]
            done = 0
            for f in as_completed(futs):
                elapsed, status, err, blen = f.result()
                done += 1
                if err:
                    errors.append(err)
                else:
                    latencies.append(elapsed)
                    if status == 200:
                        status_ok += 1
                    body_len = blen
                if done % 200 == 0 or done == total:
                    print(f"    {done}/{total}  errors={len(errors)}", flush=True)

    wall = time.perf_counter() - wall_start

    # ---- 打印结果 ----
    w = 60
    print(f"\n{'='*w}")
    print(f"  {label}  (port {port})")
    print(f"{'='*w}")
    if not latencies:
        print("  全部请求失败，无有效延迟数据")
        if errors:
            print(f"  首条错误: {errors[0]}")
        return None

    latencies.sort()
    n      = len(latencies)
    avg    = statistics.mean(latencies)
    med    = statistics.median(latencies)
    p95    = latencies[int(n * 0.95)]
    p99    = latencies[int(n * 0.99)]
    mn     = latencies[0]
    mx     = latencies[-1]
    rps    = actual_total / wall
    err_rt = len(errors) / actual_total * 100

    print(f"  模式        : {'Keep-Alive' if keepalive else '短连接（每次新建 TCP）'}")
    print(f"  并发数      : {concurrency}")
    print(f"  总请求数    : {actual_total}")
    print(f"  成功(200)   : {status_ok}")
    print(f"  错误数      : {len(errors)}  ({err_rt:.1f}%)")
    print(f"  响应体大小  : {body_len} 字节")
    print(f"  总耗时      : {wall:.3f} s")
    print(f"  吞吐量(RPS) : {rps:,.1f}")
    print(f"  延迟 avg    : {avg*1000:.2f} ms")
    print(f"  延迟 p50    : {med*1000:.2f} ms")
    print(f"  延迟 p95    : {p95*1000:.2f} ms")
    print(f"  延迟 p99    : {p99*1000:.2f} ms")
    print(f"  延迟 min    : {mn*1000:.2f} ms")
    print(f"  延迟 max    : {mx*1000:.2f} ms")

    if errors:
        uniq = list(dict.fromkeys(errors))[:3]
        print(f"  错误样本    : {uniq}")

    return {"label": label, "rps": rps, "avg": avg, "p50": med,
            "p95": p95, "p99": p99, "errors": len(errors)}


# ---------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------
def main():
    parser = argparse.ArgumentParser(
        description="bench_posts: C IOCP vs Python 压测对比"
    )
    parser.add_argument("concurrency", nargs="?", type=int, default=64,
                        help="并发线程数 (default: 64)")
    parser.add_argument("total",       nargs="?", type=int, default=1000,
                        help="总请求数 (default: 1000)")
    parser.add_argument("--keepalive", action="store_true",
                        help="使用 Keep-Alive 长连接模式")
    parser.add_argument("--only", choices=["c", "python"], default=None,
                        help="只测某一方 (c=C服务器, python=Python服务器)")
    parser.add_argument("--warmup", type=int, default=20,
                        help="每个服务器的预热请求数 (default: 20)")
    parser.add_argument("--endpoint", choices=["posts", "post"], default="posts",
                        help="测试端点: posts=/blog/api/posts  post=/blog/api/post?id=8大负载 (default: posts)")
    args = parser.parse_args()

    CONCURRENCY = args.concurrency
    TOTAL       = args.total
    KEEPALIVE   = args.keepalive
    ONLY        = args.only
    WARMUP      = args.warmup
    BENCH_PATH  = PATH_SINGLE if args.endpoint == "post" else PATH

    w = 60
    print(f"\n{'#'*w}")
    print(f"  bench_posts.py  —  {BENCH_PATH} 压测对比")
    print(f"  并发: {CONCURRENCY}  总请求: {TOTAL}  模式: {'Keep-Alive' if KEEPALIVE else '短连接'}")    
    print(f"{'#'*w}\n")

    # ---- 连通性检查 ----
    targets = []
    if ONLY != "python":
        targets.append(("C IOCP",  8080))
    if ONLY != "c":
        targets.append(("Python",  8081))

    reachable = []
    for label, port in targets:
        ok, msg = verify_response(HOST, port, BENCH_PATH)
        status_icon = "✓" if ok else "✗"
        print(f"  [{status_icon}] {label:10} :{port}  {msg}")
        if ok:
            reachable.append((label, port))
        else:
            print(f"      → 跳过 {label}（服务未就绪）")

    if not reachable:
        print("\n  所有服务均不可达，退出。")
        sys.exit(1)

    # ---- 预热 ----
    print(f"\n  预热（每服务 {WARMUP} 个请求）...")
    for label, port in reachable:
        with ThreadPoolExecutor(max_workers=min(WARMUP, CONCURRENCY)) as pool:
            futs = [pool.submit(_do_once, HOST, port, BENCH_PATH) for _ in range(WARMUP)]
            for f in as_completed(futs):
                f.result()
    print("  预热完成。\n")

    # ---- 压测 ----
    results = []
    for label, port in reachable:
        r = bench(label, port, CONCURRENCY, TOTAL, KEEPALIVE, BENCH_PATH)
        if r:
            results.append(r)

    # ---- 对比汇总 ----
    if len(results) == 2:
        r_c, r_py = results[0], results[1]
        ratio_rps = r_c["rps"] / r_py["rps"] if r_py["rps"] > 0 else float("inf")
        ratio_p99 = r_py["p99"] / r_c["p99"] if r_c["p99"] > 0 else float("inf")
        print(f"\n{'='*w}")
        print(f"  对比汇总")
        print(f"{'='*w}")
        print(f"  {'指标':<12} {'C IOCP':>14} {'Python':>14} {'倍率':>10}")
        print(f"  {'-'*50}")
        print(f"  {'RPS':<12} {r_c['rps']:>14,.1f} {r_py['rps']:>14,.1f} {ratio_rps:>9.1f}x")
        print(f"  {'avg (ms)':<12} {r_c['avg']*1000:>14.2f} {r_py['avg']*1000:>14.2f}")
        print(f"  {'p50 (ms)':<12} {r_c['p50']*1000:>14.2f} {r_py['p50']*1000:>14.2f}")
        print(f"  {'p95 (ms)':<12} {r_c['p95']*1000:>14.2f} {r_py['p95']*1000:>14.2f}")
        print(f"  {'p99 (ms)':<12} {r_c['p99']*1000:>14.2f} {r_py['p99']*1000:>14.2f} {ratio_p99:>9.1f}x")
        print(f"  {'errors':<12} {r_c['errors']:>14} {r_py['errors']:>14}")
        print(f"\n  结论: C IOCP 吞吐量是 Python 的 {ratio_rps:.1f}x，p99 延迟低 {ratio_p99:.1f}x")
    print()


if __name__ == "__main__":
    main()
