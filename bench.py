"""
HTTP / HTTPS 压测脚本
用法: python bench.py [并发数] [总请求数] [http|https]
默认: 50 并发，500 请求，https（端口 443）
      指定 http 时自动切换到端口 8080
示例:
  python bench.py              # HTTPS 50并发 500请求
  python bench.py 100 2000     # HTTPS 100并发 2000请求
  python bench.py 100 2000 http  # HTTP  100并发 2000请求
"""
import ssl
import time
import sys
import http.client
import statistics
from concurrent.futures import ThreadPoolExecutor, as_completed

HOST        = "127.0.0.1"   # 直接用 IP，避免 Windows localhost→::1 的 2s fallback 延迟
CONCURRENCY = int(sys.argv[1]) if len(sys.argv) > 1 else 50
TOTAL       = int(sys.argv[2]) if len(sys.argv) > 2 else 500
SCHEME      = sys.argv[3].lower() if len(sys.argv) > 3 else "https"
PORT        = 8080 if SCHEME == "http" else 443

# TLS context（仅 HTTPS 时使用）：忽略自签名证书验证
_ssl_ctx = ssl.create_default_context()
_ssl_ctx.check_hostname = False
_ssl_ctx.verify_mode    = ssl.CERT_NONE


def _connect():
    if SCHEME == "https":
        return http.client.HTTPSConnection(HOST, PORT, context=_ssl_ctx, timeout=10)
    else:
        return http.client.HTTPConnection(HOST, PORT, timeout=10)


def do_request(_):
    """每次新建 TCP 连接（最严苛场景）"""
    t0 = time.perf_counter()
    try:
        conn = _connect()
        conn.request("GET", "/")
        resp = conn.getresponse()
        body = resp.read()
        conn.close()
        elapsed = time.perf_counter() - t0
        return elapsed, resp.status, None
    except Exception as e:
        return time.perf_counter() - t0, 0, str(e)


def run_bench(label, concurrency, total):
    latencies = []
    errors    = []
    status_ok = 0

    wall_start = time.perf_counter()

    with ThreadPoolExecutor(max_workers=concurrency) as pool:
        futures = [pool.submit(do_request, i) for i in range(total)]
        done = 0
        for f in as_completed(futures):
            elapsed, status, err = f.result()
            done += 1
            if err:
                errors.append(err)
            else:
                latencies.append(elapsed)
                if status == 200:
                    status_ok += 1
            if done % 100 == 0 or done == total:
                print(f"  {done}/{total}  错误: {len(errors)}", flush=True)

    wall = time.perf_counter() - wall_start

    print(f"\n{'='*55}")
    print(f"  {label}")
    print(f"{'='*55}")
    if latencies:
        latencies.sort()
        n   = len(latencies)
        avg = statistics.mean(latencies)
        p50 = latencies[int(n * 0.50)]
        p90 = latencies[int(n * 0.90)]
        p99 = latencies[min(int(n * 0.99), n-1)]
        print(f"  成功: {status_ok}  失败: {len(errors)}")
        print(f"  总耗时 : {wall:.2f}s")
        print(f"  QPS    : {total / wall:.1f} req/s")
        print(f"  avg    : {avg*1000:.1f} ms")
        print(f"  p50    : {p50*1000:.1f} ms")
        print(f"  p90    : {p90*1000:.1f} ms")
        print(f"  p99    : {p99*1000:.1f} ms")
    else:
        print("  所有请求均失败！")

    if errors:
        print(f"\n  前 3 条错误:")
        for e in set(errors[:3]):
            print(f"    {e}")
    print()


def single_baseline():
    """单连接串行，测量纯延迟基线"""
    print(f"=== 单连接串行基线（10次，{SCHEME.upper()} {HOST}:{PORT}）===")
    times = []
    for _ in range(10):
        t0 = time.perf_counter()
        try:
            conn = _connect()
            conn.request("GET", "/")
            resp = conn.getresponse()
            resp.read()
            conn.close()
            times.append((time.perf_counter() - t0) * 1000)
        except Exception as e:
            print(f"  错误: {e}")
    if times:
        print(f"  min={min(times):.1f}ms  avg={statistics.mean(times):.1f}ms  max={max(times):.1f}ms\n")


if __name__ == "__main__":
    single_baseline()
    run_bench(
        f"新建连接压测  {SCHEME.upper()}  并发={CONCURRENCY}  总={TOTAL}",
        CONCURRENCY, TOTAL
    )

