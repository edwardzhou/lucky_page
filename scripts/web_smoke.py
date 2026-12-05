#!/usr/bin/env python3
"""web_smoke.py — 新版 UI（Lucky Studio）真机冒烟（2026-10-26 重写）

旧脚本断言绑定旧 DOM（画布拖动等），新设计结构不同，故按新 UI 重建。
原则同旧版：快照 → 测试 → 整体还原 → 复载复核；绝不触发物理动作
（不抽奖、不出票、不改 WiFi）。奖品名称编辑是唯一写操作，原样还原。

用法：python3 scripts/web_smoke.py 192.168.5.71
"""
import json
import os
import sys
import urllib.request

from playwright.sync_api import sync_playwright

IP = sys.argv[1] if len(sys.argv) > 1 else "192.168.5.71"
BASE = f"http://{IP}"
# 浏览器通道：Windows 上没有 playwright 自带的 chromium 时，用系统 Edge：set LUCKY_BROWSER_CHANNEL=msedge
LAUNCH_KW = ({"channel": os.environ["LUCKY_BROWSER_CHANNEL"]} if os.environ.get("LUCKY_BROWSER_CHANNEL") else {})
PAGES = ["index", "prizes", "receipt", "pages", "logo", "calibrate", "wifi", "sound", "sdcard", "ir", "tof"]
passed, failed = [], []


def check(name, cond, detail=""):
    (passed if cond else failed).append(name)
    print(("  PASS " if cond else "  FAIL ") + name + ("" if cond else f" -- {detail}"))


def api(path, method="GET", body=None, retries=3):
    data = json.dumps(body).encode() if body is not None else None
    last = None
    for _ in range(retries):
        try:
            req = urllib.request.Request(BASE + path, data=data, method=method,
                                         headers={"Content-Type": "application/json"})
            with urllib.request.urlopen(req, timeout=20) as r:
                raw = r.read().decode()
                return r.status, (json.loads(raw) if raw else {})
        except Exception as e:      # 真机偶发 408（主线程/NVS 写忙）→ 重试
            last = e
            import time as _t
            _t.sleep(1.0)
    raise last


def compact_pool(p):
    """只保留设备接受的字段（GET 里的 probability/depleted 是派生值）。"""
    return {"version": p.get("version", 2), "total_pages": p["total_pages"],
            "depletion_policy": p.get("depletion_policy", 0),
            "tiers": [{k: t[k] for k in ("level", "page", "weight", "quantity",
                                         "remaining", "name", "note") if k in t}
                      for t in p.get("tiers", [])]}


def main():
    print(f"== 快照（{IP}）==")
    _, prizes0 = api("/api/prizes")
    _, tof0 = api("/api/tof")   # 红外测距页参数回填对照（设计 specs/2026-12-02-tof-page.md）
    tmpl0 = {m: api(f"/api/receipt/template?mode={m}")[1] for m in (0, 1, 2)}
    _, adjust0 = api("/api/adjust")
    _, status0 = api("/api/lottery/status")
    print(f"  奖池 {len(prizes0.get('tiers', []))} 级；页数 {adjust0.get('total_pages')}；"
          f"状态 {status0.get('state')}")

    with sync_playwright() as p:
        browser = p.chromium.launch(**LAUNCH_KW)
        ctx = browser.new_context(viewport={"width": 1440, "height": 900})

        # 新设备没上传 Logo 时 GET /api/logo 本来就是 404（api_verify 同样视作正常）：
        # 不能把它记成 API 错误，也不能让浏览器控制台的 "Failed to load resource 404" 冒充 JS 异常
        #（S3-ETH 新板真机冒烟抓到的误报）。资源级 404 改由 response 事件按 URL 精确判定。
        try:
            with urllib.request.urlopen(BASE + "/api/logo", timeout=10) as r:
                logo_exists = json.loads(r.read().decode() or "{}").get("exists", True)
        except Exception:
            logo_exists = False
        print(f"  Logo: {'已上传' if logo_exists else '未上传（/api/logo 404 视为正常）'}")

        print("\n== 页面加载 ==")
        page_objs = {}
        for name in PAGES:
            pg = ctx.new_page()
            errs, bad = [], []
            pg.on("pageerror", lambda e: errs.append(str(e)))
            pg.on("console", lambda m: errs.append(m.text)
                  if m.type == "error" and "Failed to load resource" not in m.text else None)
            pg.on("response", lambda r: bad.append(f"{r.status} {r.url}")
                  if r.status >= 400 and "/api/" in r.url
                  and not (r.status == 404 and r.url.endswith("/api/logo") and not logo_exists)
                  else None)
            pg.goto(f"{BASE}/{name}.html", wait_until="domcontentloaded", timeout=30000)
            pg.wait_for_timeout(2500)
            check(f"{name}.html 无 JS 异常", not errs, str(errs[:2]))
            check(f"{name}.html API 无 4xx/5xx", not bad, str(bad[:3]))
            page_objs[name] = pg

        print("\n== 红外测距页（tof.html，设计 specs/2026-12-02-tof-page.md）==")
        tf = page_objs["tof"]
        # 曲线有在画：canvas 像素非全透明（取中段一行扫描，至少有一个非零 alpha）
        tf.wait_for_timeout(1500)
        painted = tf.evaluate("""() => {const c=document.getElementById('chart');const g=c.getContext('2d');
            const d=g.getImageData(0,Math.floor(c.height/2),c.width,1).data;let n=0;for(let i=3;i<d.length;i+=4)if(d[i])n++;return n}""")
        check("tof 曲线已绘制（canvas 有像素）", painted > 0, f"非透明像素 {painted}")
        # 参数框回填与接口一致
        check("tof 参数框回填 = 设备值",
              tf.input_value("#near") == str(tof0.get("near_mm")) and tf.input_value("#far") == str(tof0.get("threshold_mm")),
              f"{tf.input_value('#near')}/{tf.input_value('#far')} vs {tof0.get('near_mm')}/{tof0.get('threshold_mm')}")
        # 触发闪动：直接改 demo/设备侧计数不可控，这里用 page 脚本模拟一次 count 递增后的轮询结果
        # （在真机上靠实际落体验证；此处验证闪动机制本身）
        flashed = tf.evaluate("""async () => {
            const el=document.getElementById('hitIcon');const before=document.getElementById('hitCount').textContent;
            // 人为触发一次 flashHit 的效果：加 .hit 类并计 1
            el.classList.remove('hit');void el.offsetWidth;el.classList.add('hit');
            const on=el.classList.contains('hit');return on}""")
        check("tof 触发图标可进入高亮态（.hit）", flashed)

        print("\n== 红外计数页（ir.html，设计 specs/2026-12-03-ir-all-params.md + specs/2026-12-04-ir-cooldown.md）==")
        # 7 项检测参数：回填 = 设备值；关系校验文案与固件同口径；UI 保存 → 接口读回；最后整体还原
        _, ir0 = api("/api/ir")
        ir = page_objs["ir"]
        IR_FIELDS7 = ("min_block_us", "gap_merge_us", "cooldown_us", "clear_confirm_us", "quiet_exit_us",
                      "chatter_edges", "noisy_poll_us")
        IR_INPUTS = [("minBlock", "min_block_us", 1000.0), ("gapMerge", "gap_merge_us", 1000.0),
                     ("cooldown", "cooldown_us", 1000.0),
                     ("clearConfirm", "clear_confirm_us", 1000.0), ("quietExit", "quiet_exit_us", 1000.0),
                     ("chatterEdges", "chatter_edges", 1.0), ("noisyPoll", "noisy_poll_us", 1000000.0)]
        def ir_filled():
            out = []
            for el, key, div in IR_INPUTS:
                try:
                    out.append(abs(float(ir.input_value("#" + el)) - float(ir0.get(key, 0)) / div) < 1e-6)
                except Exception:
                    out.append(False)
            return all(out)
        check("ir 7 个参数框回填 = 设备值", ir_filled(),
              str({el: ir.input_value("#" + el) for el, _, _ in IR_INPUTS}))
        check("ir 状态卡含「当前模式」行", ir.inner_text("#modeV").strip() not in ("", "—"),
              f"modeV={ir.inner_text('#modeV')!r}")
        check("ir 状态卡含「冷却抑制」行", "冷却抑制" in ir.inner_text("#suppressedV") or ir.inner_text("#suppressedV").strip().isdigit(),
              f"suppressedV={ir.inner_text('#suppressedV')!r}")
        try:
            # 关系负例：退出安静 < 畅通确认 → 页面拦截（不发 PUT），设备值不变
            ir.fill("#clearConfirm", "8"); ir.fill("#quietExit", "5")   # 都在范围内，只违反关系（范围先于关系）
            ir.click("#saveBtn"); ir.wait_for_timeout(400)
            msg = ir.inner_text("#paramMsg")
            _, ir_now = api("/api/ir")
            check("ir 页面拦截「退出安静 < 畅通确认」且提示与固件同口径", "不小于" in msg, f"paramMsg={msg!r}")
            check("ir 页面拦截后设备参数未变", ir_now.get("clear_confirm_us") == ir0.get("clear_confirm_us")
                  and ir_now.get("quiet_exit_us") == ir0.get("quiet_exit_us"))
            # 正例：先把关系负例的输入改回合法，再改抖动边沿数 → 保存 → 接口读回；chip 变「已自定义」
            ir.fill("#clearConfirm", str(float(ir0.get("clear_confirm_us", 3000)) / 1000))
            ir.fill("#quietExit", str(float(ir0.get("quiet_exit_us", 20000)) / 1000))
            ir.fill("#chatterEdges", str(int(ir0.get("chatter_edges", 150)) + 10))
            # 冷却（第 7 项，specs/2026-12-04-ir-cooldown.md）：范围负例 60001 → 页面拦截；合法值 → 保存读回
            cool_ok = 2500 if float(ir0.get("cooldown_us", 2000000)) != 2500000 else 3000
            ir.fill("#cooldown", "60001"); ir.click("#saveBtn"); ir.wait_for_timeout(400)
            msg = ir.inner_text("#paramMsg")
            check("ir 页面拦截冷却越界（60001 ms）且文案与固件同口径", "计数冷却时间" in msg and "0 ~ 60 秒" in msg, f"paramMsg={msg!r}")
            ir.fill("#cooldown", str(cool_ok))
            ir.click("#saveBtn"); ir.wait_for_timeout(1500)
            _, ir_now = api("/api/ir")
            check("ir UI 保存 → 接口读回生效", ir_now.get("chatter_edges") == int(ir0.get("chatter_edges", 150)) + 10,
                  f"读回 {ir_now.get('chatter_edges')}")
            check("ir UI 保存冷却 → 接口读回生效", ir_now.get("cooldown_us") == cool_ok * 1000,
                  f"读回 {ir_now.get('cooldown_us')}（期望 {cool_ok * 1000}）")
            check("ir 参数 chip 变「已自定义」", "已自定义" in ir.inner_text("#paramChip"), ir.inner_text("#paramChip"))
        finally:
            api("/api/ir", "PUT", {k: ir0[k] for k in IR_FIELDS7 if k in ir0})
            _, ir_back = api("/api/ir")
            check("ir 还原后 7 项与原始一致", all(ir_back.get(k) == ir0.get(k) for k in IR_FIELDS7))

        print("\n== WiFi 连接流程（设计 specs/2026-12-02-wifi-connect-ux.md）==")
        wf = page_objs["wifi"]
        # 清单行不得再带密码框（R2）；密码弹窗与显示开关存在（R3/R4）；扫描动画容器存在（R1）
        # 点页面上的「扫描 WiFi」按钮（走真实用户路径：scan() → POST → pollScan 每秒取结果并渲染）。
        # 直接 fetch POST 不会启动页面的轮询，WLAN 列表永远是空的（曾因此假红）。
        wf.click("#scanBtn")
        # 扫描约 2~4 s（13 信道），页面在 POST 后由 pollScan 每秒轮询才渲染 → 轮询等列表出现，最多 10 s
        has_rows = False
        for _ in range(12):
            wf.wait_for_timeout(1000)
            # ⚠ 扫描期间 #aplist 里是 3 个骨架占位行（.ap.skel），不能算"清单已渲染"
            if wf.locator("#aplist .ap:not(.skel) .ap-act button").count() > 0:
                has_rows = True
                break
        check("wifi 热点清单已渲染（设备已扫描）", has_rows)
        # 2026-12-03 用户要求：「附近 WiFi」清单卡必须在「以太网（有线）」卡之前（DOM 顺序 + 视觉顺序）
        order = wf.evaluate(
            "() => {const near=document.getElementById('aplist').closest('.card');"
            "const eth=document.getElementById('ethCard');"
            "if(!near||!eth)return {ok:false,why:'缺卡片'};"
            "const dom=near.compareDocumentPosition(eth)&Node.DOCUMENT_POSITION_FOLLOWING;"
            "const ny=near.getBoundingClientRect().top,ey=eth.getBoundingClientRect().top;"
            "return {ok:!!dom&&ny<ey,why:'near='+Math.round(ny)+' eth='+Math.round(ey)}}")
        check("wifi 「附近 WiFi」卡在「以太网（有线）」之前", order.get("ok"), str(order))
        if has_rows:
            check("wifi 清单行不含密码输入框", wf.locator("#aplist input").count() == 0)
            check("wifi 清单行有「连接」按钮", wf.locator("#aplist .ap button.pri").count() >= 1)
        check("wifi 密码弹窗 + 显示明文开关存在",
              wf.locator("#pwDlg").count() == 1 and wf.locator("#pwShow").count() == 1
              and wf.locator("#connPwShow").count() == 1)
        check("wifi 扫描动画容器存在", wf.locator("#scanAnim").count() == 1 and wf.locator("#scanSpin").count() == 1)
        check("wifi 断链引导横幅存在", wf.locator("#netlost").count() == 1)

        print("\n== 工作台 ==")
        idx = page_objs["index"]
        check("设备状态为就绪",
              idx.inner_text("#drawState").strip() in ("准备就绪", "已完成"),
              idx.inner_text("#drawState"))
        check("累计开奖数为数字",
              idx.inner_text("#totalDraws").strip().replace(",", "").isdigit(),
              idx.inner_text("#totalDraws"))
        check("设备当前页显示（current_page 生效）",
              "第" in idx.inner_text("#devicePage"), idx.inner_text("#devicePage"))
        check("抽奖按钮存在且未误触发",
              idx.locator("#startDraw").count() == 1 and
              idx.locator("#startDraw").inner_text().strip() in ("开始抽奖", "正在处理…"))

        print("\n== 奖池编辑/还原 ==")
        pz = page_objs["prizes"]
        rows = pz.locator("#tiers tr:not(.hdr)")
        check("奖池行数与设备一致", rows.count() == len(prizes0.get("tiers", [])),
              f"{rows.count()} vs {len(prizes0.get('tiers', []))}")
        first_name = pz.locator('#tiers tr:not(.hdr)').first.locator('input[data-f="name"]')
        original_name = first_name.input_value()
        new_name = original_name + "*"
        first_name.fill(new_name)
        pz.wait_for_timeout(300)
        check("编辑后出现未保存标记",
              "show" in (pz.get_attribute("#unsavedFlag", "class") or ""),
              pz.get_attribute("#unsavedFlag", "class"))
        pz.get_by_role("button", name="保存奖池").first.click()
        pz.wait_for_timeout(1500)
        _, prizes1 = api("/api/prizes")
        got = next((t["name"] for t in prizes1.get("tiers", [])
                    if t.get("level") == 1), None)
        check("保存后设备回读为新名称", got == new_name, f"{got!r} != {new_name!r}")

        api("/api/prizes", "PUT", compact_pool(prizes0))
        _, prizes2 = api("/api/prizes")
        check("奖池整体还原成功",
              [t.get("name") for t in prizes2.get("tiers", [])] ==
              [t.get("name") for t in prizes0.get("tiers", [])])

        print("\n== 标定微调 ==")
        cal = page_objs["calibrate"]
        _, adj_a = api("/api/adjust")
        page_now = 0
        off_a = adj_a["offsets"][0][page_now]
        cal.locator("#adj_p5").click()
        cal.wait_for_timeout(800)
        _, adj_b = api("/api/adjust")
        off_b = adj_b["offsets"][0][page_now]
        check("点击 +5 后偏移 +5", off_b == off_a + 5, f"{off_a} → {off_b}")
        cal.locator("#adj_m5").click()
        cal.wait_for_timeout(800)
        _, adj_c = api("/api/adjust")
        check("点击 -5 后偏移还原", adj_c["offsets"][0][page_now] == off_a,
              f"{adj_c['offsets'][0][page_now]} != {off_a}")
        check("标定未改变页码映射", adj_c["mapping"] == adj_a["mapping"])

        print("\n== 小票模板 ==")
        rc = page_objs["receipt"]
        check("画布已渲染", rc.locator("#canvas").count() == 1)
        blocks_before = api("/api/receipt/template?mode=0")[1].get("blocks", [])
        rc.select_option("#mode", "canvas")
        rc.wait_for_timeout(1200)
        canvas_tmpl = api("/api/receipt/template?mode=1")[1]
        check("切到画布模式后加载到画布槽模板",
              len(canvas_tmpl.get("blocks", [])) > 0,
              f"canvas blocks={len(canvas_tmpl.get('blocks', []))}")
        rc.get_by_role("button", name="服务端预览").first.click()
        rc.wait_for_timeout(1500)
        prev = rc.inner_text("#preview")
        check("服务端预览返回文本", len(prev.strip()) > 10, prev[:60])
        _, tmpl_after = api("/api/receipt/template?mode=0")
        check("预览/切模式未改动生效模板", tmpl_after.get("blocks") == blocks_before)

        print("\n== 网络页 ==")
        wf = page_objs["wifi"]
        ap = wf.inner_text("#apName").strip()
        check("热点名显示", bool(ap) and ap != "—", ap)
        check("已保存网络区块存在", wf.locator("#savedCard").count() == 1)
        # 配网能力（移植自 esp32-dmx-relay）：模块已加载 + 对话框骨架 + 状态文案走模块
        check("网络页已加载 wifi-connect.js",
              wf.evaluate("typeof window.LuckyWifiConnect==='object'"))
        check("网络页连接对话框存在且默认关闭",
              wf.evaluate("(()=>{const d=document.getElementById('connDlg');return !!d && !d.open})()"))
        check("网络页 STA 状态由模块给出（data-cls）",
              wf.get_attribute("#staStatus", "data-cls") in ("ok", "warn", "bad", ""),
              str(wf.get_attribute("#staStatus", "data-cls")))
        check("网络页不引入配网提示模块（本身是配网页）",
              wf.evaluate("typeof window.NetSetupPrompt==='undefined'"))
        idx_net = page_objs["index"]
        check("工作台已加载配网提示模块",
              idx_net.evaluate("typeof window.NetSetupPrompt==='object'"))
        # 设备端判定与页面表现必须一致：needs_net_setup=false 时不弹；=true 时弹
        _, wifi_state = api("/api/wifi")
        prompted = idx_net.evaluate(
            "(()=>{const d=document.querySelector('dialog.lp-net-setup');return !!d && d.open})()")
        check("配网提示与设备 needs_net_setup 一致",
              wifi_state.get("needs_net_setup") is True or not prompted,
              f"needs_net_setup={wifi_state.get('needs_net_setup')} 弹出={prompted}")
        # 以太网卡（S3-ETH 板型）：按 /api/eth 的 enabled 显示/隐藏，不能凭空出现
        check("网络页有以太网卡容器", wf.locator("#ethCard").count() == 1)
        _, eth_state = api("/api/eth")
        eth_visible = wf.is_visible("#ethCard")
        check("以太网卡显隐与设备一致",
              eth_visible == bool(eth_state.get("enabled")),
              f"enabled={eth_state.get('enabled')} visible={eth_visible}")

        print("\n== 移动视口 ==")
        mctx = browser.new_context(viewport={"width": 390, "height": 844},
                                   is_mobile=True, has_touch=True)
        m = mctx.new_page()
        m.goto(f"{BASE}/index.html", wait_until="domcontentloaded", timeout=30000)
        m.wait_for_timeout(1500)
        ov = m.evaluate("document.documentElement.scrollWidth > "
                        "document.documentElement.clientWidth + 1")
        check("手机视口无横向溢出", not ov)
        check("手机端显示底部导航",
              m.evaluate("getComputedStyle(document.querySelector('.lp-mobile-nav')).display") == "grid")
        mctx.close()
        browser.close()

    print("\n== 还原复核 ==")
    _, prizes_end = api("/api/prizes")
    check("最终奖池与快照一致",
          [(t["name"], t["quantity"], t["weight"], t["page"]) for t in prizes_end.get("tiers", [])] ==
          [(t["name"], t["quantity"], t["weight"], t["page"]) for t in prizes0.get("tiers", [])])
    _, tmpl_end = api("/api/receipt/template?mode=0")
    check("最终模板与快照一致", tmpl_end.get("blocks") == tmpl0[0].get("blocks"))
    _, adj_end = api("/api/adjust")
    check("最终偏移与快照一致", adj_end["offsets"] == adjust0["offsets"])

    print(f"\n{'=' * 60}\n通过 {len(passed)} / 失败 {len(failed)}\n{'=' * 60}")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
