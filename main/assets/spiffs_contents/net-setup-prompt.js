/* net-setup-prompt.js - 通用「未配网」提示模块（能力移植自 esp32-dmx-relay，2026-11-28）
 *
 * 判定由设备端完成：GET /api/wifi 的 needs_net_setup 为 true 时提示。
 * 页面只需在 app.js 之后引入本脚本；弹窗由模块自己创建（<dialog class="lp-dialog">，走设计系统）。
 *
 * - 同一浏览器会话只提示一次（sessionStorage）
 * - 勾选「不再提示」后写入 localStorage，对当前浏览器永久生效
 * - 存储/接口/弹窗异常一律兜底，不影响页面其它功能
 * - 「去配网」跳 wifi.html（经 Lucky.link 保留 demo 参数）
 *
 * 查 /api/wifi 而不是 /api/status：后者走主线程，抽奖期间会被挡住。
 * 代码沿用 ES5 + 4 空格缩进：兼容旧版 CNA/内嵌 WebView。
 */
(function () {
    'use strict';

    var STATUS_API = '/api/wifi';
    var PROMPTED_KEY = 'lucky_net_setup_prompted';
    var OPT_OUT_KEY = 'lucky_net_setup_prompt_off';

    var pending = false;
    var dialog = null;

    /* 只认设备端给出的布尔值，缺字段/类型不对一律视为不需要提示 */
    function needsSetup(info) {
        return !!(info && info.needs_net_setup === true);
    }

    /* 隐私模式/内嵌浏览器里访问 storage 属性本身就可能抛异常 */
    function getStorage(kind) {
        try {
            return window[kind];
        } catch (e) {
            return null;
        }
    }

    function readFlag(kind, key) {
        var storage = getStorage(kind);
        if (!storage) return false;
        try {
            return storage.getItem(key) === '1';
        } catch (e) {
            return false;
        }
    }

    function writeFlag(kind, key, enabled) {
        var storage = getStorage(kind);
        if (!storage) return;
        try {
            if (enabled) {
                storage.setItem(key, '1');
            } else {
                storage.removeItem(key);
            }
        } catch (e) {
            /* 写入失败（配额/隐私模式）：不影响本次展示 */
        }
    }

    function alreadyPrompted() {
        return readFlag('sessionStorage', PROMPTED_KEY);
    }

    function markPrompted() {
        writeFlag('sessionStorage', PROMPTED_KEY, true);
    }

    function isOptedOut() {
        return readFlag('localStorage', OPT_OUT_KEY);
    }

    function setOptOut(enabled) {
        writeFlag('localStorage', OPT_OUT_KEY, !!enabled);
    }

    function el(tag, cls, text) {
        var e = document.createElement(tag);
        if (cls) e.className = cls;
        if (text != null) e.textContent = text;
        return e;
    }

    function goSetup() {
        var L = window.Lucky;
        window.location.href = (L && typeof L.link === 'function') ? L.link('wifi.html') : './wifi.html';
    }

    /* 用 createElement 搭弹窗（不用 innerHTML）：文案全是常量，也便于宿主单测 */
    function buildDialog() {
        var d = document.createElement('dialog');
        d.className = 'lp-dialog lp-net-setup';
        d.setAttribute('role', 'dialog');
        d.setAttribute('aria-modal', 'true');
        d.setAttribute('aria-labelledby', 'netSetupTitle');

        var title = el('h3', '', '设备尚未配置 WiFi');
        title.id = 'netSetupTitle';
        var intro = el('p', '', '配置后设备会接入店内无线局域网，用于自动校时；未配置时随时可连本机热点访问本页。');
        var hint = el('p', 'lp-net-setup-hint', '配网路径：「网络连接」页 → 扫描 WiFi → 选择网络并输入密码。');

        var label = el('label', 'lp-net-setup-never');
        var box = document.createElement('input');
        box.type = 'checkbox';
        box.id = 'netSetupNever';
        box.addEventListener('change', function () { setOptOut(box.checked); });
        label.appendChild(box);
        label.appendChild(el('span', '', '不再提示'));

        var actions = el('div', 'lp-dialog-actions');
        var cancel = el('button', '', '关闭');
        cancel.type = 'button';
        cancel.value = 'cancel';
        var go = el('button', 'pri', '去配网');
        go.type = 'button';
        go.value = 'go';
        actions.appendChild(cancel);
        actions.appendChild(go);

        d.appendChild(title);
        d.appendChild(intro);
        d.appendChild(hint);
        d.appendChild(label);
        d.appendChild(actions);

        d.addEventListener('click', function (e) {
            if (e.target && e.target.value) d.close(e.target.value);
        });
        d.addEventListener('close', function () {
            if (d.returnValue === 'go') goSetup();
        });
        return d;
    }

    function ensureDialog() {
        if (dialog) return dialog;
        if (!document || !document.body || !document.createElement) return null;
        dialog = buildDialog();
        document.body.appendChild(dialog);
        return dialog;
    }

    /* 返回 false = 没弹出来（调用方据此决定不写"已提示"标记） */
    function show() {
        var d = ensureDialog();
        if (!d) return false;
        if (d.open) return true;
        try {
            d.showModal();
        } catch (e) {
            return false;
        }
        return true;
    }

    function hide() {
        if (dialog && dialog.open) {
            try {
                dialog.close();
            } catch (e) {
                dialog.removeAttribute('open');
                dialog.open = false;
            }
        }
    }

    /* 进入页面时调用：已关闭、本会话已提示、已配网都不用请求 */
    function maybePrompt() {
        if (isOptedOut() || alreadyPrompted() || pending) return;
        pending = true;

        var request;
        try {
            request = fetch(STATUS_API);
        } catch (e) {
            pending = false;
            return;
        }

        request
            .then(function (resp) {
                if (!resp || !resp.ok) throw new Error('HTTP ' + (resp && resp.status));
                return resp.json();
            })
            .then(function (info) {
                if (!needsSetup(info)) return;
                if (show()) markPrompted();  // 弹窗存在才算「已提示」
            })
            .catch(function () {
                /* 接口失败不写会话标记，下次进页面重试 */
            })
            .then(function () {
                pending = false;
            });
    }

    window.NetSetupPrompt = {
        needsSetup: needsSetup,
        maybePrompt: maybePrompt,
        hide: hide,
        isOptedOut: isOptedOut,
        setOptOut: setOptOut
    };

    /* 进入页面自动判定一次（页面不必再手动调用）。
       脚本在 body 末尾引入时 DOM 已就绪；保险起见仍按 readyState 分支。 */
    function start() {
        try {
            maybePrompt();
        } catch (e) {
            /* 任何异常都不能影响页面其它功能 */
        }
    }
    if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', start);
    } else {
        start();
    }
})();
