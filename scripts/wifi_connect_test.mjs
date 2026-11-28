// wifi-connect.js（WiFi 连接状态与失败原因文案，纯逻辑）的宿主单测
// 运行：node scripts/wifi_connect_test.mjs   —— 不依赖浏览器与设备
import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';

const code = fs.readFileSync(
    new URL('../main/assets/spiffs_contents/wifi-connect.js', import.meta.url),
    'utf8'
);
const html = fs.readFileSync(
    new URL('../main/assets/spiffs_contents/wifi.html', import.meta.url),
    'utf8'
);

// 最小 window：模块只挂一个全局，不碰 DOM
const context = { window: {} };
vm.createContext(context);
vm.runInContext(code, context);
const W = context.window.LuckyWifiConnect;

// ---------------------------------------------------------------------------
// 模块导出
// ---------------------------------------------------------------------------
assert.equal(typeof W, 'object', '应导出 window.LuckyWifiConnect');
for (const fn of ['statusText', 'isConnecting', 'isFailure', 'isSuccess', 'shouldPoll',
                  'failureTitle', 'failureHints', 'failureCode']) {
    assert.equal(typeof W[fn], 'function', `应导出 ${fn}()`);
}

// ---------------------------------------------------------------------------
// 状态文案（状态卡「STA 状态」行）：优先级 = 用户断开 > 已连接 > 连接中 > 本次失败 >
// 已保存但连不上 > 未配置
// ---------------------------------------------------------------------------
{
    const cases = [
        [null, '读取失败', 'bad'],
        [{ user_disconnected: true, configured: true }, '已断开（凭据保留）', 'warn'],
        [{ sta_connected: true }, '已连接', 'ok'],
        [{ connect_pending: true, connect_target: 'Shop' }, '正在连接 Shop…', 'warn'],
        [{ connect_error: 'auth', connect_target: 'Shop' }, '连接 Shop 失败', 'bad'],
        [{ configured: true, ssid: 'A', last_error: 'auth' }, '连接 A 失败', 'bad'],
        [{ configured: true, ssid: 'A' }, '连接中…', 'warn'],
        [{}, '未配置（仅热点）', ''],
    ];
    for (const [d, text, cls] of cases) {
        const st = W.statusText(d);
        assert.deepEqual([st.text, st.cls], [text, cls], `statusText(${JSON.stringify(d)})`);
    }
    // 已连接优先于"上次失败"（连上了就不该再显示旧错误）
    assert.equal(W.statusText({ sta_connected: true, connect_error: 'auth' }).cls, 'ok');
}

// ---------------------------------------------------------------------------
// 判定小函数
// ---------------------------------------------------------------------------
{
    assert.equal(W.isConnecting({ connect_pending: true }), true);
    assert.equal(W.isConnecting({ connect_pending: false }), false);
    assert.equal(W.isConnecting(null), false);
    assert.equal(W.isFailure({ connect_error: 'auth' }), true);
    assert.equal(W.isFailure({ connect_error: '' }), false);
    assert.equal(W.isSuccess({ sta_connected: true, ssid: 'A' }, 'A'), true);
    assert.equal(W.isSuccess({ sta_connected: true, ssid: 'B' }, 'A'), false);
    assert.equal(W.isSuccess({ sta_connected: false, ssid: 'A' }, 'A'), false);
    // 轮询：连接中 / 未连接且未出结果 才继续；已出结果或已连上就停
    assert.equal(W.shouldPoll({ connect_pending: true }), true);
    assert.equal(W.shouldPoll({ sta_connected: false }), true);
    assert.equal(W.shouldPoll({ connect_error: 'auth' }), false);
    assert.equal(W.shouldPoll({ sta_connected: true }), false);
    assert.equal(W.shouldPoll(null), false);
}

// ---------------------------------------------------------------------------
// 失败标题：按分类 + 原因码给出"最可能的原因"，并带上目标 SSID
// ---------------------------------------------------------------------------
{
    const t = (error, reason, target) => W.failureTitle({
        connect_error: error, connect_error_reason: reason, connect_target: target || 'Shop'
    });
    assert.equal(t('not_found', 0), '找不到该 WiFi「Shop」');
    assert.equal(t('auth', 0), 'WiFi 密码或加密方式不匹配「Shop」');
    assert.equal(t('auth', 202), 'WiFi 密码或加密方式不匹配「Shop」');   // AUTH_FAIL
    assert.equal(t('auth', 15), 'WiFi 密码或加密方式不匹配「Shop」');    // 4WAY_HANDSHAKE_TIMEOUT
    assert.equal(t('auth', 2), 'WiFi 认证超时「Shop」');
    assert.equal(t('auth', 23), '认证方式不兼容（企业/802.1X）「Shop」');
    assert.equal(t('timeout', 203), '路由器拒绝接入「Shop」');
    assert.equal(t('timeout', 0), 'WiFi 连接超时「Shop」');
    assert.equal(t('dhcp', 0), '已连上 WiFi 但未取得 IP');
    assert.equal(t('other', 0), 'WiFi 连接失败「Shop」');
    assert.equal(t('', 0), '', '无失败 → 空标题');
    // 没有目标 SSID 时标题仍可用
    assert.equal(W.failureTitle({ connect_error: 'dhcp' }), '已连上 WiFi 但未取得 IP');
    // 原因码 201 即便分类是 timeout 也按"找不到"处理（设备分类缺失时的兜底）
    assert.equal(t('timeout', 201), '找不到该 WiFi「Shop」');
}

// ---------------------------------------------------------------------------
// 排查建议：首条就是最可能原因；具体原因码的建议优先；去重；不超过 5 条；末条兜底
// ---------------------------------------------------------------------------
{
    const hints = (error, reason) => W.failureHints({
        connect_error: error, connect_error_reason: reason, connect_target: 'Shop'
    });
    const auth = hints('auth', 202);
    assert.ok(Array.isArray(auth) && auth.length >= 3, 'auth 至少 3 条建议');
    assert.ok(auth[0].includes('密码'), 'auth 首条建议必须先说密码（最常见）');
    assert.ok(auth.length <= 5, '建议不超过 5 条（对话框放得下）');
    assert.ok(auth[auth.length - 1].includes('手机热点'), '末条是兜底建议');
    assert.equal(new Set(auth).size, auth.length, '建议不得重复');

    const notFound = hints('not_found', 201);
    assert.ok(notFound.some(x => x.includes('2.4')), 'not_found 要提 5GHz/2.4GHz');
    assert.ok(notFound.some(x => x.includes('隐藏')), 'not_found 要提隐藏 SSID');

    const dhcp = hints('dhcp', 0);
    assert.ok(dhcp[0].includes('DHCP'), 'dhcp 首条说 DHCP/地址池');

    const timeout = hints('timeout', 203);
    assert.ok(timeout.some(x => x.includes('连接数')), 'timeout(203) 要提路由器连接数已满');

    // 具体原因码建议优先于分类通用建议
    const specific = hints('auth', 15);
    assert.ok(specific[0].includes('4-Way') || specific[0].includes('握手'), '原因码 15 的专项建议排第一');

    // 注意：返回的数组来自 vm 的 realm（原型不同），不能对它用 deepStrictEqual
    assert.equal(W.failureHints({ connect_error: '' }).length, 0, '无失败 → 无建议');
}

// ---------------------------------------------------------------------------
// 原因码行
// ---------------------------------------------------------------------------
{
    assert.equal(W.failureCode({ connect_error: 'auth', connect_error_reason: 202 }), '原因码 202（认证失败）');
    assert.equal(W.failureCode({ connect_error: 'timeout', connect_error_reason: 203 }), '原因码 203（关联失败）');
    assert.equal(W.failureCode({ connect_error: 'other', connect_error_reason: 77 }), '原因码 77');
    assert.equal(W.failureCode({ connect_error: 'auth', connect_error_reason: 0 }), '', '非 WiFi 层失败无原因码');
    assert.equal(W.failureCode({ connect_error: '', connect_error_reason: 202 }), '', '无失败不出原因码');
}

// ---------------------------------------------------------------------------
// wifi.html 接线：引入模块 + 连接对话框骨架（标题/进度/建议/原因码/密码重试/取消）
// ---------------------------------------------------------------------------
{
    assert.ok(html.includes('<script src="./wifi-connect.js"></script>'), 'wifi.html 应引入 wifi-connect.js');
    assert.ok(html.includes('id="connDlg"'), 'wifi.html 应有连接对话框 #connDlg');
    for (const id of ['connTitle', 'connProgress', 'connSub', 'connHints', 'connCode', 'connPw', 'connCancel', 'connRetry']) {
        assert.ok(html.includes(`id="${id}"`), `对话框缺少 #${id}`);
    }
    assert.ok(html.includes('LuckyWifiConnect'), 'wifi.html 应使用模块');
    assert.ok(html.includes('/api/wifi/cancel'), 'wifi.html 取消应调 /api/wifi/cancel');
    assert.ok(html.includes('/api/wifi/promote'), 'wifi.html「优先」应走 /api/wifi/promote（不再要密码）');
    // 以太网卡（S3-ETH 板型）：没有以太网时整卡隐藏；状态与配置走 /api/eth
    assert.ok(html.includes('id="ethCard"'), 'wifi.html 应有以太网卡 #ethCard');
    for (const id of ['ethLink', 'ethIp', 'ethModeTag', 'ethEdit', 'ethStIp', 'ethStMask', 'ethStGw']) {
        assert.ok(html.includes(`id="${id}"`), `以太网卡缺少 #${id}`);
    }
    assert.ok(html.includes("fetch('/api/eth')"), '以太网卡应调用 /api/eth');
    assert.ok(html.includes('loadEth();'), '页面初始化应调用 loadEth()（不只是定义）');
}

console.log('PASS: wifi-connect.js 状态文案/判定/失败标题/建议/原因码/页面接线 共 9 组用例');
