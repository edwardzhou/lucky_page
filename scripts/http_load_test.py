#!/usr/bin/env python3
"""HTTP 并发压测：验证 httpd 会话 / lwip socket / TCP 窗口放大后的并发能力与吞吐。

移植自 esp32-dmx-relay 的 test/http_load_test.py（2026-11-28，网络负载配置优化），
对应现场问题「多台手机同时打开页面卡死 / 大页面在弱 WiFi 下超时」：
  - 浏览器每台最多 6 条连接，18 路并发 = 3 台手机 × 6；
  - 整页并发看「是否全部成功、有没有被重置」，单连接看「吞吐」。

只发 GET（静态页面 / 只读接口），**不触发打印、不改设备数据**。

用法：
    python scripts/http_load_test.py 192.168.5.236                 # 整页并发 18 路 × 2 轮 + 单连接吞吐
    python scripts/http_load_test.py 192.168.5.236 -n 24 -r 3
    python scripts/http_load_test.py 192.168.5.236 --page /receipt.html      # 换一个整页压测

通过标准：每轮 N/N 成功（200 且大小一致）、整轮 < 30s、单连接吞吐 > 20KB/s（低于它说明窗口/分块又退回去了）。
"""

import argparse
import concurrent.futures
import http.client
import sys
import time

failures = []

# 单连接吞吐基线：改前（2KB 分块 / 2920 窗口）本机实测约 55KB/s；改后约 270KB/s。
# 阈值取 20KB/s 是为了在弱 WiFi（RSSI ≈ -80）下也不误报，只拦"明显退回"。
MIN_SINGLE_KBPS = 20.0

BIG_PAGES = ["/", "/receipt.html", "/wifi.html", "/app.css"]
API_PATH = "/api/wifi"


def check(condition, message):
    if condition:
        print(f"PASS: {message}")
    else:
        print(f"FAIL: {message}")
        failures.append(message)


def fetch(ip, path, timeout=30.0):
    """返回 (status, body_len, elapsed, error)。每条请求新建连接（Connection: close）。
    error 区分"连不上"（SYN 无应答：设备没 IP/不可达）与"连上但读不到响应"（设备 TCP 通了、HTTP 卡住）——
    两者的根因完全不同，排障时先看这一栏。"""
    started = time.time()
    conn = http.client.HTTPConnection(ip, 80, timeout=timeout)
    try:
        conn.connect()
    except Exception as exc:
        conn.close()
        return None, 0, time.time() - started, "连不上:" + type(exc).__name__
    try:
        conn.request("GET", path, headers={"Accept-Encoding": "identity", "Connection": "close"})
        resp = conn.getresponse()
        body = resp.read()
        return resp.status, len(body), time.time() - started, None
    except Exception as exc:  # 超时/重置/半截响应：请求已发出，设备侧卡住或断开
        return None, 0, time.time() - started, "读响应失败:" + type(exc).__name__
    finally:
        conn.close()


def run_round(ip, path, concurrency):
    started = time.time()
    with concurrent.futures.ThreadPoolExecutor(max_workers=concurrency) as pool:
        results = list(pool.map(lambda _: fetch(ip, path), range(concurrency)))
    elapsed = time.time() - started

    ok = [r for r in results if r[0] == 200]
    sizes = {r[1] for r in ok}
    errors = {}
    for status, _size, _cost, error in results:
        if status != 200:
            key = error or f"HTTP {status}"
            errors[key] = errors.get(key, 0) + 1
    slowest = max(r[2] for r in results)
    throughput = sum(r[1] for r in ok) / elapsed / 1024.0
    return ok, sizes, errors, slowest, elapsed, throughput


def main():
    parser = argparse.ArgumentParser(description="HTTP 并发压测")
    parser.add_argument("ip", help="设备 IP")
    parser.add_argument("-n", "--concurrency", type=int, default=18, help="整页并发数（默认 18）")
    parser.add_argument("-r", "--rounds", type=int, default=2, help="轮数（默认 2）")
    parser.add_argument("--page", default="/", help="整页压测路径（默认 /）")
    args = parser.parse_args()
    ip = args.ip

    # 先确认可达，避免把"设备不在线"误判成"并发失败"
    status, size, _, error = fetch(ip, args.page)
    if status != 200:
        print(f"FAIL: {args.page} 单次请求应为 200（实际 {status}，{error}）—— 设备不可达？")
        return 1
    page_bytes = size
    print(f"目标 {ip}，整页 {args.page}（{page_bytes} B），并发 {args.concurrency} × {args.rounds} 轮\n")

    print("== 单连接吞吐（每个页面新建一条连接）==")
    for path in BIG_PAGES:
        status, size, cost, error = fetch(ip, path)
        if status != 200:
            check(False, f"{path} -> 200（实际 {status}，{error}）")
            continue
        kbps = size / cost / 1024.0
        print(f"  {path:<16} {size:>7} B  {cost:6.3f}s  {kbps:7.1f} KB/s")
        check(kbps >= MIN_SINGLE_KBPS, f"{path} 单连接吞吐 ≥ {MIN_SINGLE_KBPS:.0f} KB/s（实际 {kbps:.1f}）")

    print(f"\n== 整页并发：{args.concurrency} 路 × {args.rounds} 轮 ==")
    for round_index in range(1, args.rounds + 1):
        ok, sizes, errors, slowest, elapsed, throughput = run_round(ip, args.page, args.concurrency)
        print(f"round {round_index}: {len(ok)}/{args.concurrency} 成功，整轮 {elapsed:.2f}s，"
              f"最慢 {slowest:.2f}s，聚合 {throughput:.1f} KB/s"
              + (f"，错误 {errors}" if errors else ""))
        check(len(ok) == args.concurrency, f"round {round_index}: {args.concurrency}/{args.concurrency} 成功")
        check(len(sizes) <= 1, f"round {round_index}: 所有成功响应大小一致（{sizes or '无'}）")
        check(elapsed < 30.0, f"round {round_index}: 整轮耗时 < 30s（实际 {elapsed:.2f}s）")

    print(f"\n== API 并发：{args.concurrency} 路 × 1 轮（{API_PATH}）==")
    ok, _sizes, errors, slowest, elapsed, _throughput = run_round(ip, API_PATH, args.concurrency)
    print(f"{len(ok)}/{args.concurrency} 成功，整轮 {elapsed:.2f}s，最慢 {slowest:.2f}s"
          + (f"，错误 {errors}" if errors else ""))
    check(len(ok) == args.concurrency, f"API {args.concurrency}/{args.concurrency} 成功")

    print()
    if failures:
        print(f"结果: {len(failures)} 项 FAIL")
        return 1
    print("结果: 全部 PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
