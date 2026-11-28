#!/usr/bin/env python3
"""Captive Portal / DNS 应答真机回归（移植自 esp32-dmx-relay test/captive_portal_test.py，2026-11-28）。

检查内容：
  1. 系统连通性探测路径（iOS / Android / Windows）全部 302 到设备热点首页 —— 手机连上热点才会弹配网页；
  2. 首页 `/` 200、`/api/status` 200、真实页面不被误重定向；
  3. DNS 服务器：A 查询回答热点网关地址，AAAA 回 NOERROR + 0 答案（让客户端回落到 A），
     不带 EDNS0（ARCOUNT=0），应答与查询 ID 一致。

两种接入方式都能跑：
  - 电脑连设备热点：设备 IP = 192.168.4.1（默认）；
  - 局域网用 STA IP：HTTP 部分一致；DNS 服务监听所有接口，但应答固定是热点网关 192.168.4.1。

只发 GET / DNS 查询，不改设备数据。
用法: python scripts/captive_portal_test.py [设备IP] [--dns-answer 192.168.4.1]
"""

import argparse
import http.client
import socket
import struct
import sys

failures = []

PROBE_PATHS = [
    "/hotspot-detect.html",   # iOS / macOS
    "/generate_204",          # Android
    "/connecttest.txt",       # Windows
    "/ncsi.txt",              # Windows NCSI
    "/no-such-page",          # 任意未知路径
]
REAL_PAGES = ["/", "/index.html", "/wifi.html", "/app.css", "/net-setup-prompt.js"]


def check(condition, message):
    if condition:
        print(f"PASS: {message}")
    else:
        print(f"FAIL: {message}")
        failures.append(message)


def http_get(ip, path, timeout=5.0):
    """返回 (status, location, body)，不跟随重定向。"""
    conn = http.client.HTTPConnection(ip, 80, timeout=timeout)
    try:
        conn.request("GET", path, headers={"Connection": "close"})
        resp = conn.getresponse()
        body = resp.read()
        return resp.status, resp.getheader("Location"), body
    finally:
        conn.close()


def build_dns_query(name, qtype=1, query_id=0x1234, edns=False):
    header = struct.pack(">HHHHHH", query_id, 0x0100, 1, 0, 0, 1 if edns else 0)
    qname = b""
    for label in name.split("."):
        qname += bytes([len(label)]) + label.encode()
    qname += b"\x00"
    query = header + qname + struct.pack(">HH", qtype, 1)
    if edns:
        # OPT：根域名 + TYPE=41 + CLASS=4096(UDP 载荷) + TTL=0 + RDLENGTH=0
        query += bytes([0x00, 0x00, 0x29, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00])
    return query


def dns_query(ip, name, qtype=1, edns=False, timeout=3.0):
    """返回 dict(id, rcode, ancount, answer, arcount) 或 None（无应答/报文残缺）。"""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(timeout)
    try:
        query = build_dns_query(name, qtype, edns=edns)
        sock.sendto(query, (ip, 53))
        data, _ = sock.recvfrom(512)
    finally:
        sock.close()

    if len(data) < 12:
        return None
    query_id, flags, qdcount, ancount, _nscount, arcount = struct.unpack(">HHHHHH", data[:12])

    # 跳过问题段
    pos = 12
    for _ in range(qdcount):
        while pos < len(data) and data[pos] != 0:
            if data[pos] & 0xC0 == 0xC0:   # 问题名不应出现压缩指针
                return None
            pos += data[pos] + 1
        pos += 5
    if pos > len(data):
        return None

    answer = None
    for _ in range(ancount):
        if pos + 2 > len(data):
            return None
        if data[pos] & 0xC0 == 0xC0:   # 名称压缩指针
            pos += 2
        else:
            while pos < len(data) and data[pos] != 0:
                pos += data[pos] + 1
            pos += 1
        if pos + 10 > len(data):
            return None
        rtype, _rclass, _ttl, rdlength = struct.unpack(">HHIH", data[pos:pos + 10])
        pos += 10
        rdata = data[pos:pos + rdlength]
        pos += rdlength
        if rtype == 1 and rdlength == 4 and answer is None:
            answer = ".".join(str(b) for b in rdata)
    return {"id": query_id, "rcode": flags & 0x000F, "ancount": ancount,
            "answer": answer, "arcount": arcount, "qr": bool(flags & 0x8000)}


def main():
    parser = argparse.ArgumentParser(description="Captive Portal / DNS 应答真机回归")
    parser.add_argument("ip", nargs="?", default="192.168.4.1",
                        help="设备 IP（热点内通常是 192.168.4.1）")
    parser.add_argument("--dns-answer", default="192.168.4.1",
                        help="DNS A 查询期望返回的地址（热点网关，默认 192.168.4.1）")
    args = parser.parse_args()
    ip = socket.gethostbyname(args.ip)
    print(f"目标设备: {ip}\n")

    # 1. 首页 / API / 真实页面
    status, _, body = http_get(ip, "/")
    check(status == 200, f"/ -> 200（实际 {status}）")
    check(len(body) > 1024, f"/ 返回页面内容（{len(body)} B）")
    status, _, body = http_get(ip, "/api/status")
    check(status == 200, f"/api/status -> 200（实际 {status}）")
    check(b'"device"' in body, '/api/status 返回 JSON device 字段')
    for path in REAL_PAGES:
        status, location, _ = http_get(ip, path)
        check(status == 200 and location is None, f"真实页面 {path} -> 200 且不重定向（实际 {status}）")

    # 2. 系统连通性探测：全部 302 到热点首页，不能 404 / 不能 200 空页
    for path in PROBE_PATHS:
        status, location, _ = http_get(ip, path)
        check(status == 302, f"{path} -> 302（实际 {status}）")
        check(location is not None and location.startswith("http://192.168.4.1"),
              f"{path} Location 指向热点首页（实际 {location}）")

    # 3. DNS：A 查询（带 EDNS0，Android 常见）必须回答热点网关，且不带回 EDNS0
    for edns in (False, True):
        tag = "A 查询(EDNS0)" if edns else "A 查询"
        result = dns_query(ip, "connectivitycheck.gstatic.com", 1, edns=edns)
        if result is None:
            check(False, f"DNS {tag} 返回合法报文")
            continue
        check(result["qr"], f"DNS {tag} QR=1（应答）")
        check(result["id"] == 0x1234, f"DNS {tag} ID 与查询一致")
        check(result["rcode"] == 0, f"DNS {tag} RCODE=NOERROR（实际 {result['rcode']}）")
        check(result["ancount"] == 1, f"DNS {tag} ANCOUNT=1（实际 {result['ancount']}）")
        check(result["answer"] == args.dns_answer,
              f"DNS {tag} A 记录 = 热点网关 {args.dns_answer}（实际 {result['answer']}）")
        check(result["arcount"] == 0, f"DNS {tag} ARCOUNT=0（EDNS0 已丢弃，实际 {result['arcount']}）")

    # AAAA 查询：NOERROR 空答案，让客户端回落到 A
    result = dns_query(ip, "connectivitycheck.gstatic.com", qtype=28)
    if result is None:
        check(False, "DNS AAAA 查询返回合法报文")
    else:
        check(result["rcode"] == 0 and result["ancount"] == 0,
              f"DNS AAAA -> NOERROR + 0 答案（实际 rcode={result['rcode']}, ancount={result['ancount']}）")
        check(result["arcount"] == 0, f"DNS AAAA ARCOUNT=0（实际 {result['arcount']}）")

    # 并发：多台手机同时探测，DNS 不能丢包
    import concurrent.futures
    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as pool:
        replies = list(pool.map(lambda i: dns_query(ip, f"captive{i}.apple.com"), range(12)))
    answered = sum(1 for r in replies if r is not None and r["ancount"] == 1)
    check(answered == 12, f"DNS 12 路并发查询全部应答（实际 {answered}/12）")

    print()
    if failures:
        print(f"{len(failures)} 项失败")
        return 1
    print("captive_portal_test: 全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
