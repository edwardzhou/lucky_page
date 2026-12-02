# 评审 — WiFi 连接流程改造（2026-12-02）

设计：`specs/2026-12-02-wifi-connect-ux.md`。用户反馈"板卡连不上 dms_fy / wifi 连接功能崩了"，并要求：扫描动态提示、清单无密码框、点连接弹密码窗、显示明文开关。

## 一、"崩"的真因（真机复现）

- **固件无 bug**：串口 `wifi set dms_fy …` → 1.5 s 关联、3 s 拿 IP `192.168.0.111`、凭据保存、SNTP 成功。
- **真机复现**：用 STA 地址（192.168.0.111）打开 wifi.html → 点「断开 WiFi 连接」→ 设备断 STA → **浏览器与设备的链路物理断开** → 后续所有请求 `ERR_CONNECTION_TIMED_OUT`，**页面无任何提示、无限空转** → 用户感知"卡死/崩了"。
- 扫描在已连接时被设备 409 拒绝（设计如此：扫描会打断 STA），页面只显示一行 ⚠，无动作引导。
- **结论**：不是连不上 `dms_fy`，是**经 STA 访问时"断开→再连"的路径把页面自己的链路切断了**，页面没告诉用户"改用热点 192.168.4.1 继续"。这正是铁律 22 在前端面的缺失。

## 二、改动（全部在 `wifi.html` 内联 JS/CSS，不改固件接口）

| # | 需求 | 实现 |
|---|---|---|
| R1 | 扫描动态提示 | 按钮进入加载态（spinner + "扫描中…"，禁用）；列表区 **雷达扩散动画 + 3 行骨架屏 + 秒数**；完成后列表 **淡入（stagger 40 ms）**；15 s 超时自动停 |
| R2 | 清单无密码框 | 每行只保留 **SSID + 🔒/开放 + 信号条 + dBm + 「连接」**；删除行内 `<input class="pw">` |
| R3 | 点连接弹密码窗 | 新 `<dialog id="pwDlg">`：标题"连接到 <ssid>"、🔒/信号/dBm 元信息、密码框（打开即聚焦、Enter=连接）、取消/连接；**开放网络直接连不弹窗** |
| R4 | 显示明文开关 | 滑动开关（44 px 触控）切换 `type=password↔text`；默认隐藏；明文时等宽字体；关闭弹窗**立即清空密码**（不落任何存储，铁律 9）；**connDlg 的"重新输入密码"框同样加了开关** |
| R5 | 断链可恢复（修"崩"） | `accessVia`（hostname≠192.168.4.1 → sta）；所有 `fetch` 网络层失败 → `onNetError`：**STA 模式**弹红色横幅"链路已断开，请连热点 <ap_ssid> 后打开 192.168.4.1 继续"+ **10 s 倒计时自动跳转**（可留在此页）；**AP 模式**提示"检查设备是否上电/是否连着热点"+ 每 3 s 自动重试恢复后隐藏 |
| R6 | 已连接时点扫描 | 409 → 弹确认"扫描会打断当前连接…（经 STA 访问时额外警告本页会失去连接）"→ 确认后先断开（凭据保留）再扫描 |

`demo.js`：扫描 mock 改为 POST 后 2 s 内 `running:true`（演示动画用）。

## 三、踩坑

### P1 旧 `connectAp(i, secure)` 残留 → 新弹窗打不开
- **现象**：点「连接」无反应（demo 验证 R3 失败）。
- **根因**：我替换 `renderAps` 时终点锚点是 `// 一键连接` 注释，**旧 `connectAp` 在注释之后没被覆盖**；JS 后定义覆盖前面的，点击走旧函数（找 `#pw_0`）。
- **修法**：删旧函数；断言 `connectAp` 定义恰 1 处、`pw_` 不存在。**教训**：替换块时终点锚点要选在"被替换逻辑之后**不相关**的位置"，并对**同名函数计数**做断言（铁律 1 的函数版）。

### P2 `async async function`
- 锚点 `function disconnectWifi(){` 匹配到了 `async function disconnectWifi(){` 的子串 → 替换后双 `async`。`node --check` 抓住。**锚点要从行首含修饰词写全**。

### P3 `[hidden]` 被 `display:flex` 覆盖
- `.scan-anim{display:flex}` 让 `hidden` 属性失效（扫描中动画一直"可见"）。加 `.scan-anim[hidden]{display:none}`。**给自定义 display 的组件必须同时写 `[hidden]` 规则。**

### P4 demo mock 的状态变量作用域
- `let scanT0` 写在 fetch handler 闭包里 → 每次调用重置 → 2 s 延迟永不生效（R1 断言失败）。移到模块级。

### P5 PowerShell 内联 Python（再次）
- 铁律 41 已记，本轮又踩一次；之后全部用 `.tmp_*.py` 文件。

### P6 真机：经 STA 断开时 `disconnectWifi` 的 Promise 永远 pending（页面"卡死"的直接原因）
- **现象**：真机 STA 访问，点「断开」→ 确认后 **12 s 内 Promise 一直 pending**，横幅不出现、无 JS 错误。
- **根因**：设备收到 `POST /api/wifi/disconnect` 后**先断 STA 再回响应**，响应包随链路一起消失 → `await fetch()` 挂到 TCP 超时（Windows ~21 s+）。
  这正是用户感知的"崩了"：页面在等一个永远不来的响应。
- **修法**：`accessVia==='sta'` 时**不等响应**——先 `onNetError(TypeError, pending=true)` 弹引导，请求 `fetch(...).catch(()=>{})` 后台发出即可。
- **教训**：**任何会让设备离开当前链路的请求，都不能 `await` 它的响应**（铁律 22 的前端版）。

### P7 横幅插在 `#msg` 前 → `top:1320px`，在视口外
- 测试 `is_visible()` 为真（它只看 display/visibility），**但用户看不见**。
- **修法**：改 `position:fixed` 吸顶（`top:14px; left:50%; translateX(-50%); width:min(720px, 100vw-28px)`），z-index 60。
- **教训**：`is_visible()` ≠ 在视口内；断言要加 **`getBoundingClientRect().top` 在视口内**（本测试已加 `inView`）。

## 四、验证证据

| 项 | 结果 |
|---|---|
| `node --check` wifi.html 内联 JS / demo.js | 通过 |
| `node scripts/net_setup_prompt_test.mjs` | PASS 18 组 |
| `mobile_layout_check.py`（11 页） | **124 / 124** |
| demo 模式 UX 断言（playwright+Edge，17 项） | **17 / 17** |
| **真机 STA 断开引导**（192.168.0.111，playwright，8 项） | **8 / 8**：初始隐藏 → 断开后 **≤1 s 横幅出现**（`top=14 inView=true`）→ 文案含热点名+192.168.4.1 → 倒计时递减 → 「留在此页」停止 → 无 JS 异常 |
| 截图 | `wifi-disc-confirm.png`（断开确认含 STA 警告）、`wifi-netlost.png`（吸顶红色横幅 + 倒计时 + 两按钮）、`wifi-pwdlg.png`（密码弹窗 + 明文开关）、`wifi-scanning.png`（雷达+骨架屏） |

## 五、真机（已回填）
- 固件 `wifi set dms_fy` → 3 s 拿 IP，无 bug；"崩"= 前端等不到 disconnect 响应（P6）+ 横幅在视口外（P7），两者均已修并真机验证。
