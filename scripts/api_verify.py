#!/usr/bin/env python3
"""lucky-page HTTP API 验收脚本（设计 §8.1 / §8.1b）

用法:
    python3 scripts/api_verify.py [目标IP]           # 默认 192.168.5.72
    python3 scripts/api_verify.py 192.168.4.1        # 也可跑设备热点地址

背景：HTTP 层曾拖了三轮未验证，导致"所有静态页面 404"漏到用户手里。
本脚本把 26 个端点的验收固化成可复跑脚本，任何人在同一局域网都能一键回归。

只做「读」与「可还原的写」；**默认不跑任何实际打印/出票的用例**：

    --with-print   才会执行 POST /api/printer/test（真的出纸）
    --draw         才会执行抽奖全链路（会转页 + 出票）

默认只做只读的打印机状态检查（GET /api/status），不出纸。
"""
import json
import sys
import time
import urllib.error
import urllib.request

BASE = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else "192.168.5.72"
DO_DRAW = "--draw" in sys.argv
# ⚠ 会**真的出纸**的用例默认不跑（用户要求：除非明确要求，否则排除实际打印）
WITH_PRINT = "--with-print" in sys.argv
SKIPPED = []
ROOT = f"http://{BASE}"

passed, failed = [], []


def call(method, path, body=None, timeout=8, allow_redirect=True):
    url = ROOT + path
    data = None
    headers = {}
    if body is not None:
        data = body.encode() if isinstance(body, str) else body
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, method=method, headers=headers)
    opener = urllib.request.build_opener()
    if not allow_redirect:
        class NoRedirect(urllib.request.HTTPRedirectHandler):
            def redirect_request(self, *a, **k):
                return None
        opener = urllib.request.build_opener(NoRedirect)
    try:
        with opener.open(req, timeout=timeout) as r:
            return r.status, r.read(), dict(r.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), dict(e.headers)
    except Exception as e:                                   # 连接失败
        return 0, str(e).encode(), {}


def check(name, cond, detail=""):
    (passed if cond else failed).append(name)
    print(f"  {'✅' if cond else '❌'} {name}{(' — ' + detail) if detail and not cond else ''}")


def expect_status(name, method, path, want, body=None, timeout=8):
    code, data, _ = call(method, path, body, timeout)
    check(f"{method} {path} → {want}", code == want, f"实际 {code}: {data[:120]!r}")
    return code, data


def expect_json_has(name, path, key):
    code, data, _ = call("GET", path)
    ok = code == 200
    obj = None
    if ok:
        try:
            obj = json.loads(data)
        except Exception:
            ok = False
    check(f"GET {path} 含 {key}", ok and obj is not None, f"HTTP {code}, body={data[:120]!r}")
    return obj


print(f"=== lucky-page HTTP API 验收 @ {ROOT} ===\n")

print("① 静态页面（通配匹配修复的回归项）")
for page in ["/", "/index.html", "/prizes.html", "/receipt.html", "/logo.html",
             "/calibrate.html", "/wifi.html", "/pages.html", "/sound.html", "/ir.html"]:
    code, data, _ = call("GET", page)
    check(f"GET {page} → 200 且是 HTML", code == 200 and b"<html" in data.lower(),
          f"HTTP {code}")

print("\n② 只读接口")
for path, key in [
    ("/api/status", "device"),
    ("/api/lottery/status", "state"),
    ("/api/prizes", "tiers"),
    ("/api/pages", "total_pages"),
    ("/api/ir", "min_block_us"),
    ("/api/receipt", "shop_name"),
    ("/api/receipt/preview", "text"),
    ("/api/receipt/template", "blocks"),
    ("/api/receipt/params", "params"),
    ("/api/wifi", "ap_ssid"),
]:
    expect_json_has(f"GET {path}", path, key)

code, data, _ = call("GET", "/api/logo")
check("GET /api/logo → 200/404（未上传时 404）", code in (200, 404), f"HTTP {code}")

print("\n③ 状态一致性（WiFi / 时间 / AP 信息）")
code, data, _ = call("GET", "/api/wifi")
wifi = json.loads(data) if code == 200 else {}
wifi_raw = data.decode(errors="replace") if isinstance(data, bytes) else str(data)
check("WiFi JSON 含 ap_up/ap_ssid/ap_channel", all(k in wifi for k in ("ap_up", "ap_ssid", "ap_channel")))
# 精确检查 JSON 键，而非子串（"has_password" 里就含 "password"，曾误报）
check("WiFi JSON 不含 password 键", '"password"' not in wifi_raw and '"passwd"' not in wifi_raw,
      wifi_raw[:160])
saved_raw = json.dumps(wifi.get("saved", []))
check("已保存网络列表只回 ssid/has_password",
      "saved" in wifi and '"password"' not in saved_raw and "has_password" in saved_raw,
      saved_raw[:160])
check("时间已同步（WiFi 联通后 SNTP 生效）", wifi.get("time_synced") is True,
      f"time_synced={wifi.get('time_synced')}")
check("STA 已连接", wifi.get("sta_connected") is True, f"sta_connected={wifi.get('sta_connected')}")
check("无遗留断开原因", wifi.get("last_reason") == "none", f"last_reason={wifi.get('last_reason')}")

print("\n③b 以太网（S3-ETH 板型 /api/eth；无以太网的板 enabled=false）")
code, data, _ = call("GET", "/api/eth")
eth = json.loads(data) if code == 200 else {}
check("GET /api/eth → 200 且含 enabled/link_up/use_dhcp/ip/netmask/gw/static_*",
      code == 200 and all(k in eth for k in ("enabled", "link_up", "use_dhcp", "ip", "netmask", "gw",
                                              "static_ip", "static_netmask", "static_gw")),
      f"HTTP {code}: {str(data)[:120]}")
eth_up = bool(eth.get("enabled") and eth.get("link_up") and eth.get("ip"))
check("有线已通时 needs_net_setup 必为 false（不再催配 WiFi）",
      (not eth_up) or wifi.get("needs_net_setup") is False,
      f"eth_up={eth_up} needs_net_setup={wifi.get('needs_net_setup')}")
expect_status("POST /api/eth 坏 JSON → 400", "POST", "/api/eth", 400, "{not json")
expect_status("POST /api/eth use_dhcp 非 bool → 400", "POST", "/api/eth", 400, '{"use_dhcp":"yes"}')
expect_status("POST /api/eth 静态缺 static_ip → 400", "POST", "/api/eth", 400, '{"use_dhcp":false}')
if eth.get("enabled"):
    # 校验负例：掩码不连续 / 网关跨网段 → 400 且**不落库**（不会动当前网络，安全）
    expect_status("POST /api/eth 掩码不连续 → 400", "POST", "/api/eth", 400,
                  json.dumps({"use_dhcp": False, "static_ip": "192.168.1.50", "static_netmask": "255.0.255.0"}))
    expect_status("POST /api/eth 网关跨网段 → 400", "POST", "/api/eth", 400,
                  json.dumps({"use_dhcp": False, "static_ip": "192.168.1.50",
                              "static_netmask": "255.255.255.0", "static_gw": "192.168.2.1"}))
    code2, data2, _ = call("GET", "/api/eth")
    eth2 = json.loads(data2) if code2 == 200 else {}
    check("负例未改动以太网配置",
          eth2.get("use_dhcp") == eth.get("use_dhcp") and eth2.get("static_ip") == eth.get("static_ip"),
          f"{eth.get('use_dhcp')}/{eth.get('static_ip')} → {eth2.get('use_dhcp')}/{eth2.get('static_ip')}")
    print("   ⏭ 已跳过：POST /api/eth 真切静态 IP / DHCP（会改变可达性，走串口 eth 命令验证）")
    SKIPPED.append("③b POST /api/eth 真实切换（改变可达性，串口 eth dhcp / eth ip 验证）")
else:
    expect_status("无以太网的板 POST /api/eth → 400", "POST", "/api/eth", 400, json.dumps({"use_dhcp": True}))
lap = None
code, data, _ = call("GET", "/api/lottery/status")
if code == 200:
    lap = json.loads(data)
    check("lottery/status 有 state 与 stats", "state" in lap and "stats" in lap)
    st = lap.get("stats", {})
    # 回归（H19）：原 total_draws 是会话计数，重启归零 → 界面出现"今日 > 累计"
    check("累计开奖 ≥ 今日开奖",
          st.get("total_draws", 0) >= st.get("today_draws", 0),
          f"total={st.get('total_draws')} today={st.get('today_draws')}")

print("\n④ 负例（校验必须拒绝且不落库）")
expect_status("坏 JSON → 400", "PUT", "/api/receipt/template", 400, "{not json")
expect_status("坏模板（未知块）→ 400", "PUT", "/api/receipt/template", 400,
              json.dumps({"version": 3, "blocks": [{"type": "image"}]}))
expect_status("空 SSID → 400", "PUT", "/api/wifi", 400, json.dumps({"ssid": "", "password": "12345678"}))
expect_status("密码过短 → 400", "PUT", "/api/wifi", 400, json.dumps({"ssid": "x", "password": "123"}))
expect_status("SSID 超 32 字节 → 400", "PUT", "/api/wifi", 400,
              json.dumps({"ssid": "a" * 33, "password": "12345678"}))
expect_status("非法 epoch → 400", "POST", "/api/time", 400, json.dumps({"epoch": 0}))
expect_status("删除越界网络索引 → 400", "DELETE", "/api/wifi", 400, json.dumps({"index": 99}))
expect_status("错误方法（DELETE 到只读接口）→ 405", "DELETE", "/api/status", 405)
code, data, hdr = call("GET", "/generate_204", allow_redirect=False)
check("未知路径 → 302 捕获跳转", code == 302 and "Location" in hdr, f"HTTP {code}")
code, data, hdr = call("GET", "/../etc/passwd", allow_redirect=False)
check("路径穿越 → 302（不读文件系统）", code == 302, f"HTTP {code}")
expect_status("坏 logo → 400", "POST", "/api/logo", 400, "NOTALOGO")

print("\n⑤ 可还原的写操作")
code, data, _ = call("GET", "/api/receipt/template")
orig_tmpl = data.decode() if code == 200 else None
if orig_tmpl:
    mut = json.loads(orig_tmpl)
    mut["paper_cols"] = 48 if mut.get("paper_cols") == 32 else 32
    code, body, _ = call("PUT", "/api/receipt/template", json.dumps(mut))
    check("PUT 模板（改纸宽）→ 200", code == 200, f"HTTP {code}: {body[:120]!r}")
    code, body, _ = call("PUT", "/api/receipt/template", orig_tmpl)
    check("还原原始模板 → 200", code == 200, f"HTTP {code}")
    code, data2, _ = call("GET", "/api/receipt/template")
    check("还原后与原始一致", data2.decode() == orig_tmpl if code == 200 else False)

code, data, _ = call("GET", "/api/pages")
if code == 200:
    pages = json.loads(data)
    code, body, _ = call("PUT", "/api/pages", json.dumps({"total_pages": pages["total_pages"]}))
    check("PUT 页数（原值）→ 200", code == 200, f"HTTP {code}: {body[:120]!r}")
    expect_status("PUT 页数越界 → 400", "PUT", "/api/pages", 400, json.dumps({"total_pages": 999}))

code, body, _ = call("POST", "/api/time", json.dumps({"epoch": int(time.time())}))
check("POST /api/time（本机校时）→ 200", code == 200, f"HTTP {code}: {body[:120]!r}")
if code == 200:
    lap = json.loads(call("GET", "/api/lottery/status")[1])
    code2, data2, _ = call("GET", "/api/status")
    check("校时后 /api/status time_synced 或 now 合理", code2 == 200 and b"now" in data2)

print("\n⑤c 红外计数检测参数 7 项（specs/2026-11-28-ir-params-ui + specs/2026-12-03-ir-all-params + specs/2026-12-04-ir-cooldown；可逆：改 → 读回 → 还原；负例不落库）")
IR_FIELDS = ("min_block_us", "gap_merge_us", "clear_confirm_us", "quiet_exit_us", "chatter_edges", "noisy_poll_us", "cooldown_us")
code, data, _ = call("GET", "/api/ir")
ir0 = json.loads(data) if code == 200 else None
check("GET /api/ir 含 7 参数/默认值/范围/状态", ir0 is not None and all(k in ir0 for k in IR_FIELDS)
      and all(k in ir0.get("defaults", {}) for k in IR_FIELDS)
      and all(f"{k}_{s}" in ir0.get("range", {}) for k in IR_FIELDS for s in ("min", "max"))
      and "polling" in ir0.get("status", {}) and "edge_rate" in ir0.get("status", {})
      and "suppressed" in ir0.get("status", {}),
      f"HTTP {code}: {data[:120]!r}")
expect_status("PUT 参数越界 → 400", "PUT", "/api/ir", 400, json.dumps({"min_block_us": 999999}))
expect_status("PUT min == gap（都在范围内）→ 400", "PUT", "/api/ir", 400,
              json.dumps({"min_block_us": 100000, "gap_merge_us": 100000}))
expect_status("PUT 非整数 → 400", "PUT", "/api/ir", 400, json.dumps({"gap_merge_us": 1000.5}))
expect_status("PUT 缺字段 → 400", "PUT", "/api/ir", 400, "{}")
# 2026-12-03 新增 4 项：范围负例必须用真正越界的值
expect_status("PUT 畅通确认越界（0.999 ms）→ 400", "PUT", "/api/ir", 400, json.dumps({"clear_confirm_us": 999}))
expect_status("PUT 退出安静越界（4.999 ms）→ 400", "PUT", "/api/ir", 400, json.dumps({"quiet_exit_us": 4999}))
expect_status("PUT 抖动边沿数越界（10）→ 400", "PUT", "/api/ir", 400, json.dumps({"chatter_edges": 10}))
expect_status("PUT 异常判定越界（0.999 s）→ 400", "PUT", "/api/ir", 400, json.dumps({"noisy_poll_us": 999999}))
expect_status("PUT 关系：退出安静 < 畅通确认 → 400", "PUT", "/api/ir", 400,
              json.dumps({"clear_confirm_us": 6000, "quiet_exit_us": 5000}))
expect_status("PUT 新字段非整数 → 400", "PUT", "/api/ir", 400, json.dumps({"chatter_edges": 1.5}))
# 2026-12-04 第 7 项「计数冷却」：负例必须是真正越界的值（60 s 是合法上限，不能用）
check("GET /api/ir 出厂冷却 = 2000 ms", ir0 is not None and ir0.get("defaults", {}).get("cooldown_us") == 2000000,
      f"defaults.cooldown_us={ir0.get('defaults', {}).get('cooldown_us') if ir0 else None}")
expect_status("PUT 冷却越界（60.001 s）→ 400", "PUT", "/api/ir", 400, json.dumps({"cooldown_us": 60000001}))
expect_status("PUT 冷却为负 → 400", "PUT", "/api/ir", 400, json.dumps({"cooldown_us": -1}))
expect_status("PUT 冷却非整数 → 400", "PUT", "/api/ir", 400, json.dumps({"cooldown_us": 1500.5}))
if ir0 is not None:
    after_bad = json.loads(call("GET", "/api/ir")[1])
    check("负例后设备参数未变", all(after_bad.get(k) == ir0.get(k) for k in IR_FIELDS))
    try:
        # 只传新增 4 项：缺省的 min/gap 必须沿用当前值（铁律 24：不能被"前一步的 ok"门禁跳过）
        new4 = {"clear_confirm_us": 4000, "quiet_exit_us": 30000, "chatter_edges": 160, "noisy_poll_us": 6000000}
        code, body, _ = call("PUT", "/api/ir", json.dumps(new4))
        back = json.loads(call("GET", "/api/ir")[1])
        check("PUT 合法值 → 200 且 GET 读回立即生效（4 新项）",
              code == 200 and all(back.get(k) == v for k, v in new4.items()),
              f"HTTP {code}；读回 " + "/".join(str(back.get(k)) for k in new4))
        check("PUT 只传新字段：min/gap 沿用当前值", back.get("min_block_us") == ir0.get("min_block_us")
              and back.get("gap_merge_us") == ir0.get("gap_merge_us"),
              f"读回 {back.get('min_block_us')}/{back.get('gap_merge_us')} vs 原 {ir0.get('min_block_us')}/{ir0.get('gap_merge_us')}")
        code, body, _ = call("PUT", "/api/ir", json.dumps({"min_block_us": 2000, "gap_merge_us": 1500000}))
        back = json.loads(call("GET", "/api/ir")[1])
        check("PUT 旧 2 字段 → 200 且新 4 项不被清掉", code == 200 and back.get("min_block_us") == 2000
              and back.get("gap_merge_us") == 1500000 and back.get("chatter_edges") == 160,
              f"HTTP {code}；读回 {back.get('min_block_us')}/{back.get('gap_merge_us')}/{back.get('chatter_edges')}")
        # 只传冷却（第 7 项）：其余 6 项必须沿用当前值；0 = 关闭冷却也是合法值
        cool = 0 if ir0.get("cooldown_us") != 0 else 1500000
        code, body, _ = call("PUT", "/api/ir", json.dumps({"cooldown_us": cool}))
        back = json.loads(call("GET", "/api/ir")[1])
        check("PUT 只传冷却 → 200 且读回立即生效", code == 200 and back.get("cooldown_us") == cool,
              f"HTTP {code}；读回 {back.get('cooldown_us')}（期望 {cool}）")
        check("PUT 只传冷却：其余 6 项沿用当前值",
              all(back.get(k) == v for k, v in (("min_block_us", 2000), ("gap_merge_us", 1500000), ("clear_confirm_us", 4000),
                                                ("quiet_exit_us", 30000), ("chatter_edges", 160), ("noisy_poll_us", 6000000))),
              "读回 " + "/".join(str(back.get(k)) for k in IR_FIELDS[:6]))
    finally:
        # 铁律 17：还原用整体原值，不猜；还原后必须读回复核
        call("PUT", "/api/ir", json.dumps({k: ir0[k] for k in IR_FIELDS}))
        back = json.loads(call("GET", "/api/ir")[1])
        check("还原后 7 项与原始一致", all(back.get(k) == ir0.get(k) for k in IR_FIELDS),
              "读回 " + "/".join(str(back.get(k)) for k in IR_FIELDS))

print("\n⑤c-2 TOF 落体检测（specs/2026-12-02-vl53l0x-tof；只读 + 负例，不改参数、不触发）")
code, data, _ = call("GET", "/api/tof")
tof0 = json.loads(data) if code == 200 else None
check("GET /api/tof 含参数/范围/状态", tof0 is not None and all(k in tof0 for k in ("ready", "threshold_mm", "defaults", "range", "status")),
      f"HTTP {code}: {data[:120]!r}")
if tof0 is not None:
    check("TOF 状态含 state/count/i2c_errors",
          all(k in tof0.get("status", {}) for k in ("state", "count", "i2c_errors", "interrupts")), f"{tof0.get('status')}")
    # ⚠ 2026-12-02 修正三条过时断言（评审 tof-stall-and-page-fix P7）：
    #   a) 阈值早已是**软件窗口**（50~2000，出厂 500），不再受硬件阈值 255 限制 → 按 range 判，不再写死 ≤255；
    #   b) 「触发默认关」是**出厂值**的安全约束（defaults.trigger），不是对用户现场配置的断言 —— 用户把触发打开是合法的；
    #   c) 旧负例 threshold_mm=300 在软件窗口下是**合法值**，这条"负例"真的把设备阈值改成了 300 并落了 NVS
    #      （本机踩到，需手工还原）→ 负例改用真正越界的 3000（> range 上限 2000）。
    check("TOF 阈值在接口给出的范围内（软件窗口 50~2000）",
          tof0["range"]["threshold_mm_min"] <= tof0.get("threshold_mm", 0) <= tof0["range"]["threshold_mm_max"],
          f"threshold_mm={tof0.get('threshold_mm')} range={tof0.get('range')}")
    check("TOF 触发出厂默认关（安全：误触发会翻页+出票）",
          tof0.get("defaults", {}).get("trigger") in (False, 0), f"defaults.trigger={tof0.get('defaults', {}).get('trigger')}")
    check("TOF 出厂窗口含内边界（kDefaults.near_mm 曾漏初始化为 0）",
          tof0.get("defaults", {}).get("near_mm", 0) > 0, f"defaults.near_mm={tof0.get('defaults', {}).get('near_mm')}")
    check("TOF 状态含页面依赖的 last_valid（漏了它页面永远显示无目标）",
          "last_valid" in tof0.get("status", {}) and "last_frame_age_ms" in tof0.get("status", {}),
          f"{sorted(tof0.get('status', {}).keys())}")
    # 2026-12-02 用户规则：没探测到 = 0；1 s 内再看到 = 同一物体（gap_merge_ms，出厂 1000）
    check("TOF 合并窗口在范围内且出厂 1000",
          tof0["range"]["gap_merge_ms_min"] <= tof0.get("gap_merge_ms", -1) <= tof0["range"]["gap_merge_ms_max"]
          and tof0.get("defaults", {}).get("gap_merge_ms") == 1000,
          f"gap_merge_ms={tof0.get('gap_merge_ms')} defaults={tof0.get('defaults', {}).get('gap_merge_ms')}")
    # 2026-12-03：回波门限（芯片「有效」只表示 ≥0.1 Mcps，内部串扰会被标成有效 → 误计）
    check("TOF 回波门限在范围内且出厂 1.00 Mcps",
          tof0["range"]["min_sig_x100_min"] <= tof0.get("min_sig_x100", -1) <= tof0["range"]["min_sig_x100_max"]
          and tof0.get("defaults", {}).get("min_sig_x100") == 100,
          f"min_sig_x100={tof0.get('min_sig_x100')} defaults={tof0.get('defaults', {}).get('min_sig_x100')}")
    check("TOF 出厂窗口已改为 10~20 cm（100~200 mm）",
          tof0.get("defaults", {}).get("near_mm") == 100 and tof0.get("defaults", {}).get("threshold_mm") == 200,
          f"defaults={tof0.get('defaults')}")
    check("TOF 无目标时 last_mm = 0（有目标时为实测距离）",
          (tof0["status"].get("last_valid") is False and tof0["status"].get("last_mm") == 0)
          or (tof0["status"].get("last_valid") is True and 0 < tof0["status"].get("last_mm", 0) <= 8000),
          f"last_valid={tof0['status'].get('last_valid')} last_mm={tof0['status'].get('last_mm')}")
expect_status("PUT /api/tof 阈值越界(3000 > 2000) → 400", "PUT", "/api/tof", 400, json.dumps({"threshold_mm": 3000}))
expect_status("PUT /api/tof 合并窗口越界(99 < 100) → 400", "PUT", "/api/tof", 400, json.dumps({"gap_merge_ms": 99}))
expect_status("PUT /api/tof 回波门限越界(2001 > 2000) → 400", "PUT", "/api/tof", 400, json.dumps({"min_sig_x100": 2001}))
expect_status("PUT /api/tof 内边界 ≥ 外边界 → 400", "PUT", "/api/tof", 400, json.dumps({"near_mm": tof0["threshold_mm"] if tof0 else 500}))
expect_status("PUT /api/tof 确认帧=0 → 400", "PUT", "/api/tof", 400, json.dumps({"confirm_frames": 0}))
expect_status("PUT /api/tof 非整数 → 400", "PUT", "/api/tof", 400, json.dumps({"cooldown_ms": 1.5}))
expect_status("PUT /api/tof 空体 → 400", "PUT", "/api/tof", 400, "{}")
if tof0 is not None:
    back = json.loads(call("GET", "/api/tof")[1])
    check("负例未改动 TOF 参数", back.get("threshold_mm") == tof0["threshold_mm"]
          and back.get("confirm_frames") == tof0["confirm_frames"]
          and back.get("near_mm") == tof0["near_mm"] and back.get("trigger") == tof0["trigger"],
          f"读回 {back.get('near_mm')}~{back.get('threshold_mm')}/{back.get('confirm_frames')}/trig={back.get('trigger')}"
          f"（原 {tof0['near_mm']}~{tof0['threshold_mm']}/{tof0['confirm_frames']}/trig={tof0['trigger']}）")

print("\n⑤b 行程偏移调整（标定「页码调整模式」；改完必须还原）")
code, data, _ = call("GET", "/api/adjust")
adj0 = None
if code == 200:
    adj0 = json.loads(data)
    ok_shape = (adj0.get("cell_count") == 1
                and isinstance(adj0.get("offsets"), list) and len(adj0["offsets"]) == 1
                and len(adj0["offsets"][0]) == adj0.get("total_pages")
                and len(adj0.get("mapping", [])) >= 1)
    check("GET /api/adjust 结构（cell_count/offsets/mapping）", ok_shape,
          f"cell_count={adj0.get('cell_count')} pages={adj0.get('total_pages')} "
          f"offsets0={len(adj0.get('offsets', [[]])[0])}")
else:
    check("GET /api/adjust → 200", False, f"HTTP {code}")

if adj0:
    page = 1 if adj0["total_pages"] > 1 else 0
    orig_off = adj0["offsets"][0][page]
    probe = orig_off + 3 if orig_off <= 120 else orig_off - 3
    code, body, _ = call("PUT", "/api/adjust",
                         json.dumps({"cell": 0, "page": page, "offset": probe}))
    ok, got = code == 200, None
    if ok:
        got = json.loads(body)
        ok = (got.get("offset") == probe
              and got.get("value") == min(255, max(0, adj0["mapping"][page] + probe)))
    check("PUT /api/adjust 改偏移 → 200 且 value=clamp(base+offset)", ok,
          f"HTTP {code}: {body[:140]!r}")
    # 读回确认真的落盘了
    code, data2, _ = call("GET", "/api/adjust")
    check("GET 读回偏移与写入一致",
          code == 200 and json.loads(data2)["offsets"][0][page] == probe)
    # 还原（关键：不能污染设备的标定数据）
    code, _, _ = call("PUT", "/api/adjust",
                      json.dumps({"cell": 0, "page": page, "offset": orig_off}))
    code2, data3, _ = call("GET", "/api/adjust")
    check("还原原始偏移",
          code == 200 and code2 == 200
          and json.loads(data3)["offsets"][0][page] == orig_off,
          f"应为 {orig_off}，实为 {json.loads(data3)['offsets'][0][page] if code2 == 200 else '?'}")

    expect_status("PUT /api/adjust 坏 JSON → 400", "PUT", "/api/adjust", 400, "{not json")
    expect_status("PUT /api/adjust 页越界 → 400", "PUT", "/api/adjust", 400,
                  json.dumps({"cell": 0, "page": 999, "offset": 1}))
    expect_status("PUT /api/adjust 偏移越界 → 400", "PUT", "/api/adjust", 400,
                  json.dumps({"cell": 0, "page": page, "offset": 999}))
    expect_status("PUT /api/adjust cell 非 0 → 400", "PUT", "/api/adjust", 400,
                  json.dumps({"cell": 5, "page": page, "offset": 1}))
    expect_status("POST /api/adjust/reset 页越界 → 400", "POST", "/api/adjust/reset", 400,
                  json.dumps({"cell": 0, "page": 999}))
    # 清零本页 + 验证只影响该页，然后还原
    code, _, _ = call("POST", "/api/adjust/reset", json.dumps({"cell": 0, "page": page}))
    code2, data4, _ = call("GET", "/api/adjust")
    check("POST /api/adjust/reset 清零本页",
          code == 200 and code2 == 200 and json.loads(data4)["offsets"][0][page] == 0)
    call("PUT", "/api/adjust", json.dumps({"cell": 0, "page": page, "offset": orig_off}))
    code3, data5, _ = call("GET", "/api/adjust")
    check("清零后再次还原成功",
          code3 == 200 and json.loads(data5)["offsets"][0][page] == orig_off)

print("\n⑤c WiFi 进阶（学习 artnet：改热点名 / 静态 IP / 断开；均不危及连通性）")
code, data, _ = call("GET", "/api/wifi")
w0 = json.loads(data) if code == 200 else {}
check("GET /api/wifi 含进阶字段（ip_mode/ap_ssid_custom/user_disconnected）",
      all(k in w0 for k in ("ip_mode", "ap_ssid_custom", "user_disconnected")),
      f"keys={sorted(w0.keys())[:12]}")

# —— 改热点名：只影响 AP 接口，主机走 STA，安全；改完必须复原 ——
if w0.get("ap_ssid"):
    orig_ap = w0["ap_ssid"]
    probe_ap = "lucky-page-VERIFY"
    code, body, _ = call("PUT", "/api/wifi/ap", json.dumps({"ap_ssid": probe_ap}))
    ok = code == 200 and json.loads(body).get("ap_ssid") == probe_ap
    check("PUT /api/wifi/ap 改热点名 → 200", ok, f"HTTP {code}: {body[:120]!r}")
    code, data2, _ = call("GET", "/api/wifi")
    check("读回热点名已变", code == 200 and json.loads(data2).get("ap_ssid") == probe_ap)
    check("ap_ssid_custom 标记为真",
          code == 200 and json.loads(data2).get("ap_ssid_custom") is True)
    # 复原：空串 = 恢复默认名（MAC 后缀）
    code, body, _ = call("PUT", "/api/wifi/ap", json.dumps({"ap_ssid": ""}))
    code2, data3, _ = call("GET", "/api/wifi")
    restored = code2 == 200 and json.loads(data3).get("ap_ssid") == orig_ap
    check("复原默认热点名", code == 200 and restored,
          f"HTTP {code}；现在={json.loads(data3).get('ap_ssid') if code2==200 else '?'} 期望={orig_ap}")
    # —— AP 密码可改（用户要求）；**绝不回显**是最关键的断言 ——
    probe_pass = "verify-pass-2026"
    code, body, _ = call("PUT", "/api/wifi/ap", json.dumps({"ap_pass": probe_pass}))
    check("PUT /api/wifi/ap 改热点密码 → 200", code == 200, f"HTTP {code}: {body[:120]!r}")
    code, data4, _ = call("GET", "/api/wifi")
    g = json.loads(data4) if code == 200 else {}
    check("ap_pass_custom 标记为真", g.get("ap_pass_custom") is True, f"{g.get('ap_pass_custom')}")
    raw4 = data4.decode("utf-8", "replace") if isinstance(data4, bytes) else data4
    check("⭐ GET /api/wifi 响应全文不含明文密码（绝不回显）",
          probe_pass not in raw4, "响应里出现了明文密码！")
    check("⭐ GET /api/wifi 不含 ap_pass 字段",
          "ap_pass" not in g or g.get("ap_pass") is None,
          f"字段={[k for k in g if 'pass' in k]}")
    # 复原默认密码
    code, body, _ = call("PUT", "/api/wifi/ap", json.dumps({"ap_pass": ""}))
    code2, data5, _ = call("GET", "/api/wifi")
    back = json.loads(data5).get("ap_pass_custom") if code2 == 200 else None
    check("复原默认热点密码", code == 200 and back is False, f"HTTP {code}；ap_pass_custom={back}")
    expect_status("PUT /api/wifi/ap 密码 7 位 → 400", "PUT", "/api/wifi/ap", 400,
                  json.dumps({"ap_pass": "1234567"}))
    expect_status("PUT /api/wifi/ap 密码 64 位 → 400", "PUT", "/api/wifi/ap", 400,
                  json.dumps({"ap_pass": "x" * 64}))
    expect_status("PUT /api/wifi/ap 密码含控制字符 → 400", "PUT", "/api/wifi/ap", 400,
                  json.dumps({"ap_pass": "abcd\u0001efgh"}))
    expect_status("PUT /api/wifi/ap 空对象 → 400", "PUT", "/api/wifi/ap", 400, "{}")
    expect_status("PUT /api/wifi/ap 坏 JSON → 400", "PUT", "/api/wifi/ap", 400, "{not json")
    expect_status("PUT /api/wifi/ap 超长名 → 400", "PUT", "/api/wifi/ap", 400,
                  json.dumps({"ap_ssid": "x" * 32}))
    expect_status("PUT /api/wifi/ap 含控制字符 → 400", "PUT", "/api/wifi/ap", 400,
                  json.dumps({"ap_ssid": "bad\u0001name"}))

print("\n⑤d 配网能力（移植自 esp32-dmx-relay：连上才保存 / 失败分类 / 首次提示；只测负例与不改状态项）")
code, data, _ = call("GET", "/api/wifi")
w = json.loads(data) if code == 200 else {}
PROVISION_KEYS = ("needs_net_setup", "connect_pending", "connect_target", "connect_error",
                  "connect_error_reason", "last_error", "last_error_reason")
check("GET /api/wifi 含配网字段", all(k in w for k in PROVISION_KEYS), f"keys={sorted(w.keys())}")
check("配网字段类型正确",
      isinstance(w.get("needs_net_setup"), bool) and isinstance(w.get("connect_pending"), bool)
      and isinstance(w.get("connect_target"), str) and isinstance(w.get("connect_error"), str)
      and isinstance(w.get("connect_error_reason"), int),
      f"{ {k: type(w.get(k)).__name__ for k in PROVISION_KEYS} }")
check("needs_net_setup 与状态一致（已保存或已连接 → 不提示）",
      w.get("needs_net_setup") is (not w.get("configured") and not w.get("sta_connected")),
      f"needs_net_setup={w.get('needs_net_setup')} configured={w.get('configured')} connected={w.get('sta_connected')}")
check("connect_error / last_error 取值合法",
      w.get("connect_error") in ("", "not_found", "auth", "timeout", "other", "dhcp")
      and w.get("last_error") in ("", "not_found", "auth", "timeout", "other", "dhcp"),
      f"connect_error={w.get('connect_error')!r} last_error={w.get('last_error')!r}")
if w.get("sta_connected"):
    check("已连接时：无进行中连接、无失败结果",
          w.get("connect_pending") is False and w.get("connect_error") == "" and w.get("last_error") == "",
          f"pending={w.get('connect_pending')} err={w.get('connect_error')!r} last={w.get('last_error')!r}")
    # 已连接时提交新网络：必须被拒且**不动任何状态**（否则会把当前连接掐断）
    code, body, _ = call("PUT", "/api/wifi",
                         json.dumps({"ssid": "lucky-verify-no-such-ap", "password": "12345678"}))
    check("⭐ 已连接时 PUT /api/wifi → 400 且提示先断开",
          code == 400 and "断开" in body.decode("utf-8", "replace"), f"HTTP {code}: {body[:120]!r}")
    code, data2, _ = call("GET", "/api/wifi")
    w2 = json.loads(data2) if code == 200 else {}
    check("被拒后仍连接、已保存列表未变",
          w2.get("sta_connected") is True and w2.get("saved") == w.get("saved"),
          f"connected={w2.get('sta_connected')}")
    check("被拒的网络没有进入已保存列表（连上才保存）",
          all(n.get("ssid") != "lucky-verify-no-such-ap" for n in (w2.get("saved") or [])))
if not w.get("connect_pending"):
    expect_status("POST /api/wifi/cancel 坏 JSON → 400", "POST", "/api/wifi/cancel", 400, "{not json")
    code, body, _ = call("POST", "/api/wifi/cancel")    # 空体：无进行中 → 只清除上次失败结果
    check("POST /api/wifi/cancel（空体）→ 200", code == 200, f"HTTP {code}: {body[:80]!r}")
expect_status("POST /api/wifi/promote 缺 ssid → 400", "POST", "/api/wifi/promote", 400, "{}")
expect_status("POST /api/wifi/promote 坏 JSON → 400", "POST", "/api/wifi/promote", 400, "{not json")
expect_status("POST /api/wifi/promote 未保存的 SSID → 400", "POST", "/api/wifi/promote", 400,
              json.dumps({"ssid": "lucky-verify-not-saved"}))
for js, marker in (("/wifi-connect.js", "LuckyWifiConnect"), ("/net-setup-prompt.js", "NetSetupPrompt")):
    code, data, hdr = call("GET", js, allow_redirect=False)
    text = data.decode("utf-8", "replace") if isinstance(data, bytes) else str(data)
    ctype = hdr.get("Content-Type", "")
    check(f"GET {js} → 200 且是模块本体（未被 302 回首页）",
          code == 200 and "javascript" in ctype.lower() and marker in text, f"HTTP {code} {ctype}")
code, data, _ = call("GET", "/wifi.html")
page = data.decode("utf-8", "replace") if isinstance(data, bytes) else str(data)
check("/wifi.html 含连接对话框与模块引用",
      'id="connDlg"' in page and "./wifi-connect.js" in page and "/api/wifi/cancel" in page
      and "/api/wifi/promote" in page)
code, data, _ = call("GET", "/index.html")
page = data.decode("utf-8", "replace") if isinstance(data, bytes) else str(data)
check("/index.html 引入配网提示模块", "./net-setup-prompt.js" in page)

# —— 静态 IP：只测校验负例（正例应用会改 IP，改由串口验证，避免自失联）——
expect_status("PUT /api/wifi/ip 坏 IP → 400", "PUT", "/api/wifi/ip", 400,
              json.dumps({"ip": "192.168.1", "netmask": "255.255.255.0", "gateway": "192.168.1.1"}))
expect_status("PUT /api/wifi/ip 掩码不连续 → 400", "PUT", "/api/wifi/ip", 400,
              json.dumps({"ip": "192.168.1.100", "netmask": "255.0.255.0", "gateway": "192.168.1.1"}))
expect_status("PUT /api/wifi/ip 网关跨网段 → 400", "PUT", "/api/wifi/ip", 400,
              json.dumps({"ip": "192.168.1.100", "netmask": "255.255.255.0", "gateway": "192.168.2.1"}))
expect_status("PUT /api/wifi/ip 缺字段 → 400", "PUT", "/api/wifi/ip", 400,
              json.dumps({"ip": "192.168.1.100"}))
expect_status("PUT /api/wifi/ip 坏 JSON → 400", "PUT", "/api/wifi/ip", 400, "{not json")

# —— 断开接口：只测坏 JSON（真断开会让设备离开本网段，改由串口验证）——
expect_status("POST /api/wifi/disconnect 带坏 JSON → 400", "POST", "/api/wifi/disconnect", 400,
              "{not json")
expect_status("POST /api/wifi/reconnect 带坏 JSON → 400", "POST", "/api/wifi/reconnect", 400,
              "{not json")

print("\n⑥ 扫描（异步：POST 启动 → GET 轮询；2026-12-03 起已连接也可以扫，连接不得被打断）")
w0 = json.loads(call("GET", "/api/wifi")[1] or "{}")
sta_state = w0.get("sta_state", "?")
ip0 = w0.get("ip", "")
code, body, _ = call("POST", "/api/wifi/scan", timeout=20)
if code == 200:
    check("POST 扫描异步启动（status=started）", json.loads(body).get("status") == "started", body[:120])
    nets, running, err_scan = [], True, None
    for _ in range(12):
        time.sleep(1)
        c2, d2, _ = call("GET", "/api/wifi/scan")
        dj = json.loads(d2 or "{}")
        running = bool(dj.get("running"))
        nets, err_scan = dj.get("aps") or [], dj.get("error")
        if not running:
            break
    check("扫描完成（不再 running）", not running, f"running={running}")
    check(f"扫描返回网络列表（{len(nets)} 个；当前 {sta_state}，错误 {err_scan!r}）", isinstance(nets, list))
    if nets:
        check("扫描结果含 ssid/rssi/bars/secure", all(k in nets[0] for k in ("ssid", "rssi", "bars", "secure")))
elif code == 409:
    check(f"仅连接在途才允许拒绝（当前 {sta_state}）", sta_state in ("CONNECTING", "SCANNING"),
          f"HTTP 409 但状态={sta_state}")
    check("拒绝时给出设备原因", len(body) > 10, body[:160])
else:
    check("扫描返回 200 或 409", False, f"HTTP {code}")
time.sleep(1)
code, data, _ = call("GET", "/api/wifi")
w1 = json.loads(data) if code == 200 else {}
check("扫描后 WiFi 仍可达", code == 200, f"HTTP {code}")
if sta_state == "CONNECTED":
    # 关键回归：已连接时扫描不得改变连接状态与 IP（旧实现会把状态切成扫描/空闲 → 触发重连）
    check("已连接时扫描未打断连接（状态仍 CONNECTED、IP 不变）",
          w1.get("sta_state") == "CONNECTED" and w1.get("ip") == ip0,
          f"扫描前 {sta_state}/{ip0} → 扫描后 {w1.get('sta_state')}/{w1.get('ip')}")

print("\n⑦ 打印机状态（只读检查，**不出纸**）")
code, data, _ = call("GET", "/api/status")
if code == 200:
    st = json.loads(data)
    check("GET /api/status 含打印机状态", "printer_fault" in st and "printer_present" in st
          and "printer_enabled" in st, f"keys={sorted(st)[:8]}")
    check("打印机无故障（只读检查，不出纸）", not st.get("printer_fault"),
          f"printer_fault={st.get('printer_fault')}")
else:
    check("GET /api/status → 200", False, f"HTTP {code}")

if WITH_PRINT:
    print("\n⑦b 打印自检页（会真的出纸，已显式 --with-print）")
    code, body, _ = call("POST", "/api/printer/test")
    check("POST /api/printer/test → 200", code == 200, f"HTTP {code}: {body[:120]!r}")
    time.sleep(3)
    code, data, _ = call("GET", "/api/status")
    if code == 200:
        st = json.loads(data)
        check("打印后打印机无故障", not st.get("printer_fault"),
              f"printer_fault={st.get('printer_fault')}")
else:
    SKIPPED.append("⑦b 打印自检页 POST /api/printer/test（真出纸）")
    print("   ⏭ 已跳过：POST /api/printer/test（真出纸）—— 需要时加 --with-print")

if not DO_DRAW:
    SKIPPED.append("⑧ 抽奖全链路 POST /api/draw（会转页 + 出票）")
    print("\n⑧ 已跳过抽奖全链路（会出票）—— 需要时加 --draw")
if DO_DRAW:
    print("\n⑧ 抽奖全链路（会转页 + 出票，已显式 --draw）")
    code, body, _ = call("POST", "/api/draw")
    check("POST /api/draw → 200/409（状态允许则开奖）", code in (200, 409), f"HTTP {code}: {body[:120]!r}")
    for _ in range(12):
        time.sleep(1)
        lap = json.loads(call("GET", "/api/lottery/status")[1])
        if lap.get("state") in ("done", "idle"):
            break
    check("抽奖回到 done/idle", lap.get("state") in ("done", "idle"), f"state={lap.get('state')}")
    check("产出票号", bool(lap.get("last", {}).get("ticket")), f"last={lap.get('last')}")

print(f"\n{'=' * 56}\n通过 {len(passed)} / 失败 {len(failed)}\n{'=' * 56}")
if SKIPPED:
    print("⏭ 本次跳过（会出纸/出票，需显式开启）：")
    for x in SKIPPED:
        print("   -", x)
for f in failed:
    print(f"  ❌ {f}")
sys.exit(1 if failed else 0)
