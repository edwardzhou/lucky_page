// net-setup-prompt.js（通用「未配网」提示模块）的宿主单测
// 运行：node scripts/net_setup_prompt_test.mjs —— node:vm + 最小 DOM/存储/fetch，不依赖浏览器与设备
import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';

const ASSETS = new URL('../main/assets/spiffs_contents/', import.meta.url);
const code = fs.readFileSync(new URL('net-setup-prompt.js', ASSETS), 'utf8');

const PROMPTED_KEY = 'lucky_net_setup_prompted';
const OPT_OUT_KEY = 'lucky_net_setup_prompt_off';

// 最小 DOM：dialog 元素 + 复选框；只实现模块用到的部分
function makeElement(tag, opts) {
    const el = {
        tagName: tag.toUpperCase(), className: '', open: false, returnValue: '', checked: false,
        _attrs: {}, _listeners: {}, innerHTML: '', children: [],
        setAttribute(k, v) { this._attrs[k] = String(v); },
        getAttribute(k) { return k in this._attrs ? this._attrs[k] : null; },
        removeAttribute(k) { delete this._attrs[k]; if (k === 'open') this.open = false; },
        addEventListener(t, fn) { (this._listeners[t] = this._listeners[t] || []).push(fn); },
        fire(t, ev) { for (const fn of this._listeners[t] || []) fn(ev || { target: this }); },
        appendChild(child) { this.children.push(child); return child; },
        querySelector(sel) {   // 递归查找 #id
            for (const c of this.children) {
                if ('#' + c.id === sel) return c;
                const hit = c.querySelector(sel);
                if (hit) return hit;
            }
            return null;
        },
    };
    if (tag === 'dialog') {
        el.showModal = function () {
            if (opts.showModalThrows) throw new Error('InvalidStateError');
            this.open = true;
        };
        el.close = function (v) { this.returnValue = v || ''; this.open = false; this.fire('close'); };
    }
    if (tag === 'input') el.id = 'netSetupNever';
    return el;
}

function makeEnv(status, opts = {}) {
    const session = new Map();
    if (opts.prompted) session.set(PROMPTED_KEY, '1');
    const local = new Map();
    if (opts.optedOut) local.set(OPT_OUT_KEY, '1');
    const appended = [];
    const requests = [];

    const sessionStorage = {
        getItem: (k) => {
            if (opts.sessionGetThrows) throw new Error('SecurityError');
            return session.has(k) ? session.get(k) : null;
        },
        setItem: (k, v) => session.set(k, String(v)),
        removeItem: (k) => session.delete(k),
    };
    const localStorage = {
        getItem: (k) => local.has(k) ? local.get(k) : null,
        setItem: (k, v) => {
            if (opts.localSetThrows) throw new Error('QuotaExceededError');
            local.set(k, String(v));
        },
        removeItem: (k) => local.delete(k),
    };

    const context = {
        document: {
            readyState: opts.loading ? 'loading' : 'complete',
            _domListeners: [],
            addEventListener(t, fn) { if (t === 'DOMContentLoaded') this._domListeners.push(fn); },
            body: opts.noBody ? null : { appendChild: (el) => { appended.push(el); } },
            createElement: (tag) => makeElement(tag, opts),
        },
        sessionStorage,
        localStorage,
        location: { href: '' },
        // 模块加载时就会自动判定一次，所以自定义 fetch 必须在**运行模块之前**装好
        fetch: opts.fetchFactory ? opts.fetchFactory(requests, opts) : (async (path) => {
            requests.push(path);
            if (opts.fetchReject) throw new Error('network down');
            const ok = !opts.httpError;
            return {
                ok, status: ok ? 200 : 500,
                json: async () => {
                    if (opts.badJson) throw new SyntaxError('bad json');
                    return status;
                },
            };
        }),
        console,
    };
    if (opts.withLucky) context.Lucky = { link: (n) => './' + n + '?demo=1' };
    context.window = context;
    vm.createContext(context);
    vm.runInContext(code, context);
    return { context, appended, requests, session, local, api: context.NetSetupPrompt };
}

// 等待 maybePrompt 内部的 promise 链跑完
const flush = () => new Promise((r) => setTimeout(r, 0));
const dialogOf = (env) => env.appended.find((e) => e.tagName === 'DIALOG');
const shown = (env) => { const d = dialogOf(env); return !!(d && d.open); };

// 0) 模块导出
{
    const env = makeEnv(null);
    for (const fn of ['needsSetup', 'maybePrompt', 'hide', 'isOptedOut', 'setOptOut']) {
        assert.equal(typeof env.api[fn], 'function', `应导出 NetSetupPrompt.${fn}()`);
    }
}

// 1) 设备端判定需要配网 → 弹窗 + 写会话标记，只请求一次 /api/wifi（不走主线程的 /api/status）
{
    const env = makeEnv({ needs_net_setup: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), true, 'needs_net_setup=true 应弹出配网提示');
    assert.equal(env.session.get(PROMPTED_KEY), '1', '弹过一次后应写入会话标记');
    assert.deepEqual(env.requests, ['/api/wifi'], '应查询 /api/wifi 判断');
    const d = dialogOf(env);
    assert.ok(d.className.includes('lp-dialog'), '弹窗应复用设计系统的 .lp-dialog');
    assert.equal(d.getAttribute('aria-modal'), 'true', '弹窗应声明 aria-modal');
    const text = JSON.stringify(d);
    assert.ok(text.includes('设备尚未配置 WiFi'), '标题文案');
    assert.ok(text.includes('不再提示'), '应有「不再提示」复选框');
    assert.ok(text.includes('去配网'), '应有「去配网」按钮');
}

// 2) 已配网/已联网 → 不弹、不写标记
{
    const env = makeEnv({ needs_net_setup: false });
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), false, 'needs_net_setup=false 不应弹');
    assert.equal(env.session.has(PROMPTED_KEY), false, '未提示不应写会话标记');
}

// 3) 本会话已提示过 → 连请求都不发
{
    const env = makeEnv({ needs_net_setup: true }, { prompted: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(env.requests.length, 0, '已提示过不应再请求');
    assert.equal(shown(env), false, '已提示过不应再弹');
}

// 4) 已勾选「不再提示」→ 连请求都不发
{
    const env = makeEnv({ needs_net_setup: true }, { optedOut: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(env.requests.length, 0, '已 opt-out 不应请求');
    assert.equal(shown(env), false, '已 opt-out 不应弹');
}

// 5) 接口异常（网络错误 / HTTP 500 / 非法 JSON）→ 不弹、不写标记（下次进页面重试）
for (const o of [{ fetchReject: true }, { httpError: true }, { badJson: true }]) {
    const env = makeEnv({ needs_net_setup: true }, o);
    await flush();
    assert.equal(shown(env), false, `接口失败(${JSON.stringify(o)})不应弹`);
    assert.equal(env.session.has(PROMPTED_KEY), false, `接口失败(${JSON.stringify(o)})不应写会话标记`);
    env.api.maybePrompt();   // 手动再试一次：同样兜底
    await flush();
    assert.equal(shown(env), false, `接口失败后重试(${JSON.stringify(o)})仍不应弹`);
}

// 5c) 没有 document.body（页面还没渲染完）→ 不写标记，避免把「没弹出来」记成已提示
{
    const env = makeEnv({ needs_net_setup: true }, { noBody: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(env.session.has(PROMPTED_KEY), false, '弹窗缺失时不应写会话标记');
    assert.equal(env.requests.length, 1, '弹窗缺失仍应完成一次状态查询');
}

// 5d) sessionStorage 读取抛异常（隐私模式）→ 照常弹一次，不抛到页面
{
    const env = makeEnv({ needs_net_setup: true }, { sessionGetThrows: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), true, '存储不可用时仍应弹一次');
}

// 5e) showModal 抛异常（被其它模态占用等）→ 不写标记、不抛到页面
{
    const env = makeEnv({ needs_net_setup: true }, { showModalThrows: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(env.session.has(PROMPTED_KEY), false, '没弹出来不应记成已提示');
}

// 6) needsSetup 边界：只认设备端布尔值
{
    const env = makeEnv(null);
    assert.equal(env.api.needsSetup(null), false, '无数据不提示');
    assert.equal(env.api.needsSetup({}), false, '缺字段不提示');
    assert.equal(env.api.needsSetup({ needs_net_setup: 1 }), false, '非 bool 不当作需要提示');
    assert.equal(env.api.needsSetup({ needs_net_setup: true }), true, 'bool true 才提示');
}

// 7) hide() 关闭弹窗
{
    const env = makeEnv({ needs_net_setup: true });
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), true);
    env.api.hide();
    assert.equal(shown(env), false, 'hide() 应关闭弹窗');
    // 再弹一次仍可显示（元素复用，不重复创建）
    env.api.maybePrompt();
    await flush();
    assert.equal(env.appended.filter((e) => e.tagName === 'DIALOG').length, 1, '弹窗元素应复用');
}

// 8) 勾选「不再提示」后：跨会话（新 sessionStorage）也不弹、不请求
{
    const env = makeEnv({ needs_net_setup: true });
    env.api.setOptOut(true);
    assert.equal(env.api.isOptedOut(), true, '勾选后应读回已关闭状态');
    assert.equal(env.local.get(OPT_OUT_KEY), '1', '「不再提示」应写 localStorage（跨会话）');

    const next = makeEnv({ needs_net_setup: true }, { optedOut: true });
    next.api.maybePrompt();
    await flush();
    assert.equal(next.requests.length, 0, '已勾选不再提示时不应请求');
    assert.equal(shown(next), false, '已勾选不再提示时不应弹');
}

// 9) 取消勾选后恢复提示
{
    const env = makeEnv({ needs_net_setup: true });
    env.api.setOptOut(true);
    env.api.setOptOut(false);
    assert.equal(env.api.isOptedOut(), false, '取消勾选后应恢复提示');
    assert.equal(env.local.has(OPT_OUT_KEY), false, '取消勾选应删掉 localStorage 标记');
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), true, '取消勾选后应重新弹');
}

// 10) localStorage 写入失败（配额/隐私模式）→ 不抛异常，仍能弹
{
    const env = makeEnv({ needs_net_setup: true }, { localSetThrows: true });
    env.api.setOptOut(true);
    assert.equal(env.api.isOptedOut(), false, '写入失败时不应假装已关闭');
    env.api.maybePrompt();
    await flush();
    assert.equal(shown(env), true, '存储不可用时仍应弹一次');
}

// 11) 并发只发一次请求（模块自动判定那次在途时，再手动调用也不重复）
{
    let resolveFetch;
    const env = makeEnv({ needs_net_setup: true }, {
        fetchFactory: (requests) => (path) => {
            requests.push(path);
            return new Promise((resolve) => {
                resolveFetch = () => resolve({ ok: true, status: 200, json: async () => ({ needs_net_setup: true }) });
            });
        },
    });
    env.api.maybePrompt();
    env.api.maybePrompt();
    assert.equal(env.requests.length, 1, '请求进行中不应重复发起');
    resolveFetch();
    await flush();
    assert.equal(shown(env), true, '请求完成后应弹窗');
}

// 12) 「去配网」→ 跳 wifi.html（经 Lucky.link 保留 demo 参数；无 Lucky 时退回相对路径）
{
    const a = makeEnv({ needs_net_setup: true }, { withLucky: true });
    a.api.maybePrompt();
    await flush();
    const d = dialogOf(a);
    d.close('go');
    assert.equal(a.context.location.href, './wifi.html?demo=1', '有 Lucky.link 时应经它跳转');
    assert.equal(shown(a), false, '跳转前弹窗已关闭');

    const b = makeEnv({ needs_net_setup: true });
    b.api.maybePrompt();
    await flush();
    dialogOf(b).close('go');
    assert.equal(b.context.location.href, './wifi.html', '无 Lucky 时退回 ./wifi.html');

    const c = makeEnv({ needs_net_setup: true });
    c.api.maybePrompt();
    await flush();
    dialogOf(c).close('cancel');
    assert.equal(c.context.location.href, '', '「关闭」不跳转');
}

// 13) 勾选复选框 → 写入「不再提示」
{
    const env = makeEnv({ needs_net_setup: true });
    env.api.maybePrompt();
    await flush();
    const box = dialogOf(env).querySelector('#netSetupNever');
    assert.ok(box, '弹窗里应有 #netSetupNever 复选框');
    box.checked = true;
    box.fire('change');
    assert.equal(env.local.get(OPT_OUT_KEY), '1', '勾选应写 localStorage');
}

// 14) 接线：除 wifi.html（本身就是配网页）外所有页面都在 app.js 之后引入模块；wifi.html 不引
{
    const pages = fs.readdirSync(ASSETS).filter((f) => f.endsWith('.html'));
    assert.ok(pages.length >= 9, `页面数异常：${pages.length}`);
    const tag = '<script src="./net-setup-prompt.js"></script>';
    for (const p of pages) {
        const html = fs.readFileSync(new URL(p, ASSETS), 'utf8');
        const at = html.indexOf(tag);
        if (p === 'wifi.html') {
            assert.equal(at, -1, 'wifi.html 不应引入配网提示（用户已在配网页）');
            continue;
        }
        assert.ok(at > 0, `${p} 应引入 net-setup-prompt.js`);
        assert.ok(at > html.indexOf('<script src="./app.js"></script>'), `${p} 应在 app.js 之后引入（用到 Lucky.link）`);
        assert.equal(html.split(tag).length - 1, 1, `${p} 只应引入一次`);
    }
}

// 15) 自动接线：页面加载后**不手动调用**也要判定一次（真机浏览器冒烟抓到过"导出了却没人调用"）。
//     readyState=loading → 等 DOMContentLoaded；已就绪 → 立即查。
{
    const env = makeEnv({ needs_net_setup: true });   // readyState=complete，未调用 maybePrompt
    await flush();
    assert.equal(shown(env), true, '模块加载后应自动判定并弹出，不需要页面调用');
    assert.equal(env.requests.length, 1, '自动判定只请求一次');
    env.api.maybePrompt();                           // 之后再手动调也不重复请求
    await flush();
    assert.equal(env.requests.length, 1, '已提示过后手动调用不重复请求');

    const lazy = makeEnv({ needs_net_setup: true }, { loading: true });
    await flush();
    assert.equal(lazy.requests.length, 0, 'DOM 未就绪时不提前请求');
    lazy.context.document._domListeners.forEach((fn) => fn());
    await flush();
    assert.equal(shown(lazy), true, 'DOMContentLoaded 后应弹出');

    const quiet = makeEnv({ needs_net_setup: false });
    await flush();
    assert.equal(shown(quiet), false, '已配网时自动判定不弹');
}

// 17) 导航一致性（specs/2026-11-28-ir-params-ui §8）：侧栏 markup 在每个页面各有一份，手改最容易漏页 ——
//     每个 html 都要有且只有 1 个「红外计数」导航项，且紧跟在「网络连接」之后（"设备与品牌"分组末尾）；
//     ir.html 自身带 class="on" aria-current="page"，其它页不得带（高亮由 app.js 按 URL 判定，静态 on 只是预渲染提示）。
{
    const pages = fs.readdirSync(ASSETS).filter((f) => f.endsWith('.html'));
    assert.ok(pages.length >= 10, `页面数异常：${pages.length}（应有 10 页，含 ir.html）`);
    for (const p of pages) {
        const html = fs.readFileSync(new URL(p, ASSETS), 'utf8');
        const count = html.split('href="./ir.html"').length - 1;
        assert.equal(count, 1, `${p} 应有且只有 1 个 ir.html 导航项（实际 ${count}）`);
        const at = html.indexOf('href="./ir.html"');
        const after = html.indexOf('<span>网络连接</span></a>');
        assert.ok(after > 0 && at > after, `${p} 的 ir.html 导航项应紧跟在「网络连接」之后`);
        assert.ok(html.indexOf('</nav>', after) > at, `${p} 的 ir.html 导航项应在同一个 nav 内`);
        const self = html.includes('data-page="ir"');
        const marked = html.includes('href="./ir.html" class="on" aria-current="page"');
        assert.equal(marked, self, `${p}：只有 ir.html 自身带 class="on"（self=${self} marked=${marked}）`);
    }
}

// 18) 页面身份一致（2026-11-28 真机截图抓到：ir.html 由 sound.html 派生时漏改顶栏面包屑，手机端顶栏显示成「音效」）：
//     每页 面包屑 == <h1>，<title> 以 <h1> 开头，data-page == 文件名。派生页面必须过这一关。
{
    const pages = fs.readdirSync(ASSETS).filter((f) => f.endsWith('.html'));
    for (const p of pages) {
        const html = fs.readFileSync(new URL(p, ASSETS), 'utf8');
        const h1 = (html.match(/<h1>([^<]+)<\/h1>/) || [])[1];
        const crumb = (html.match(/<span class="lp-breadcrumb-slash">\/<\/span><span>([^<]+)<\/span>/) || [])[1];
        const title = (html.match(/<title>([^<]+)<\/title>/) || [])[1];
        const page = (html.match(/data-page="([^"]+)"/) || [])[1];
        assert.ok(h1 && crumb && title && page, `${p}：缺少 h1 / 面包屑 / title / data-page 之一`);
        assert.equal(crumb, h1, `${p}：顶栏面包屑「${crumb}」应等于 h1「${h1}」`);
        assert.ok(title.startsWith(h1), `${p}：<title>「${title}」应以「${h1}」开头`);
        assert.equal(page, p.replace(/\.html$/, ''), `${p}：data-page「${page}」应等于文件名`);
    }
}

console.log('PASS: 未配网提示 判定/会话标记/不再提示/接口与存储兜底/弹窗缺失/并发/去配网跳转/复选框/10 页接线/自动判定/导航一致/页面身份一致 共 18 组用例');
