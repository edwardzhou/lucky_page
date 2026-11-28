/* wifi-connect.js - WiFi 连接状态与失败原因文案（纯逻辑，node 可单测：scripts/wifi_connect_test.mjs）。
 *
 * 能力移植自 esp32-dmx-relay 的 wifi-connect.js（2026-11-28）：
 * - 设备端（wifi_manager）给出失败分类 connect_error 与驱动原因码 connect_error_reason；
 *   本模块只负责把它们翻译成用户看得懂的标题 / 排查建议 / 原因码行。
 * - 页面只认这几个字段，不在这里做任何网络请求或 DOM 操作。
 *
 * 代码沿用 ES5 + 4 空格缩进：兼容旧版 CNA / 内嵌 WebView。
 */
(function () {
    'use strict';

    /* ESP WiFi 断开原因码 → 名称（只列用户可能遇到的） */
    var REASON_NAMES = {
        2: '认证超时',
        14: 'MIC 校验失败',
        15: '4-Way 握手超时',
        23: '802.1X 认证失败',
        201: '找不到该 AP',
        202: '认证失败',
        203: '关联失败',
        204: '握手超时',
        205: '连接失败'
    };

    /* 具体原因码对应的首要建议，优先于分类通用建议 */
    var REASON_HINTS = {
        2: '认证超时：先靠近路由器重试；仍失败时检查信号强度和路由器 MAC 过滤',
        14: 'MIC 校验失败：通常是密码错或加密方式不匹配，确认路由器为 WPA2-PSK/AES',
        15: '4-Way 握手超时：优先核对密码；若密码正确，检查 WPA3/PMF 兼容与信号强度',
        23: '802.1X 企业认证：本设备不支持 WPA2-EAP，请改用 WPA2-PSK 个人版',
        201: '找不到 AP：确认在 2.4GHz 覆盖范围内、SSID 未隐藏，且不是 5GHz 专用',
        202: '认证失败：核对密码；检查 MAC 地址过滤、接入控制或加密方式',
        203: '关联失败：常见于路由器连接数已满、拒绝新设备或频段引导，重启路由器后再试',
        204: '握手超时：密码错或信号弱最常见；靠近路由器并确认加密方式',
        205: '连接失败：路由器拒绝接入或链路不稳定；重启 AP 后再试'
    };

    var FALLBACK_LINE = '排除以上原因后可重启路由器、改用手机热点验证，或确认该密码在手机上能连上。';

    var HINTS = {
        auth: [
            'WiFi 密码错误（最常见）：注意大小写，中英文标点和首尾空格都算字符',
            '路由器加密方式不兼容：仅 WPA3、企业认证（WPA2-EAP）或已改过加密方式时可能连不上',
            '路由器开启了 MAC 地址过滤/接入控制，本设备被拒绝'
        ],
        not_found: [
            '该 WiFi 已关闭、超出覆盖范围，或信号太弱扫不到',
            '该网络是 5 GHz 专用，本设备只支持 2.4 GHz',
            'SSID 被路由器隐藏，或名称里的特殊字符导致匹配不上'
        ],
        timeout: [
            '信号弱或距离太远，握手超时；可挪近路由器再试',
            '路由器已达最大连接数，或拒绝了本设备接入',
            '路由器刚重启/改过信道，等十几秒重新扫描再试'
        ],
        dhcp: [
            '设备已关联 WiFi，但路由器没有分配 IP：检查 DHCP 是否开启、地址池是否耗尽',
            '确认没有启用需要网页认证/Captive Portal 的网络',
            '可重启路由器或在路由器上删除旧租约后重试'
        ],
        other: [
            '设备端 WiFi 配置失败，可重试一次，仍失败请重启设备',
            '若刚改过路由器设置，请确认 SSID 与密码后重新扫描'
        ]
    };

    var MAX_LINES = 5;   // 对话框放得下的上限（含兜底）

    function isConnecting(info) {
        return !!(info && info.connect_pending);
    }

    function isFailure(info) {
        return !!(info && info.connect_error);
    }

    function isSuccess(info, target) {
        return !!(info && info.sta_connected && info.ssid === target);
    }

    /* 轮询是否还要继续：连接中 / 未连接且尚未出结果 */
    function shouldPoll(info) {
        return !!info && (isConnecting(info) || (!isFailure(info) && !info.sta_connected));
    }

    /* 状态卡「STA 状态」行。优先级：用户断开 > 已连接 > 连接中 > 本次失败 > 已保存但连不上 > 未配置 */
    function statusText(info) {
        if (!info) return { text: '读取失败', cls: 'bad' };
        if (info.user_disconnected) return { text: '已断开（凭据保留）', cls: 'warn' };
        if (info.sta_connected) return { text: '已连接', cls: 'ok' };
        if (isConnecting(info)) return { text: '正在连接 ' + (info.connect_target || 'WiFi') + '…', cls: 'warn' };
        if (isFailure(info)) return { text: '连接 ' + (info.connect_target || 'WiFi') + ' 失败', cls: 'bad' };
        if (info.configured) {
            // 已保存的网络在后台连不上（例如路由器改了密码）：同样给出失败状态
            if (info.last_error) return { text: '连接 ' + (info.ssid || 'WiFi') + ' 失败', cls: 'bad' };
            return { text: '连接中…', cls: 'warn' };
        }
        return { text: '未配置（仅热点）', cls: '' };
    }

    /* info 可以是用户发起那次的 {connect_error, connect_error_reason, connect_target}，
       也可以是后台重连的 {last_error, last_error_reason, ssid}（failureInfo() 转换） */
    function failureInfo(d) {
        if (!d) return { connect_error: '', connect_error_reason: 0, connect_target: '' };
        if (d.connect_error) {
            return { connect_error: d.connect_error, connect_error_reason: d.connect_error_reason || 0, connect_target: d.connect_target || '' };
        }
        return { connect_error: d.last_error || '', connect_error_reason: d.last_error_reason || 0, connect_target: d.ssid || '' };
    }

    function failureTitle(info) {
        var kind = info && info.connect_error;
        var reason = (info && info.connect_error_reason) || 0;
        var ssid = (info && info.connect_target) || '';
        if (!kind) return '';
        var title;
        if (kind === 'dhcp') {
            title = '已连上 WiFi 但未取得 IP';   // 与具体哪个网络无关，不带 SSID
            return title;
        }
        if (kind === 'not_found' || reason === 201) {
            title = '找不到该 WiFi';
        } else if (kind === 'auth' && reason === 23) {
            title = '认证方式不兼容（企业/802.1X）';
        } else if (kind === 'auth' && reason === 2) {
            title = 'WiFi 认证超时';
        } else if (kind === 'auth' && (!reason || reason === 14 || reason === 15 || reason === 202 || reason === 204)) {
            // 原因码 0（非 WiFi 层）也归到这里：认证类失败不给"密码错"的指引等于没提示
            title = 'WiFi 密码或加密方式不匹配';
        } else if (kind === 'timeout' && reason === 203) {
            title = '路由器拒绝接入';
        } else if (kind === 'timeout') {
            title = 'WiFi 连接超时';
        } else if (kind === 'auth') {
            title = 'WiFi 认证失败';
        } else {
            title = 'WiFi 连接失败';
        }
        return ssid ? title + '「' + ssid + '」' : title;
    }

    function failureHints(info) {
        var kind = info && info.connect_error;
        var reason = (info && info.connect_error_reason) || 0;
        if (!kind) return [];
        var lines = [];
        if (reason && REASON_HINTS[reason]) {
            lines.push(REASON_HINTS[reason]);   // 具体原因码的建议最优先
        }
        var common = (HINTS[kind] || HINTS.other).slice();
        for (var i = 0; i < common.length && lines.length < MAX_LINES - 1; i++) {
            if (lines.indexOf(common[i]) < 0) lines.push(common[i]);
        }
        lines.push(FALLBACK_LINE);
        return lines;
    }

    function failureCode(info) {
        var reason = info && info.connect_error_reason;
        if (!reason || !isFailure(info)) return '';
        var name = REASON_NAMES[reason];
        return name ? '原因码 ' + reason + '（' + name + '）' : '原因码 ' + reason;
    }

    window.LuckyWifiConnect = {
        statusText: statusText,
        isConnecting: isConnecting,
        isFailure: isFailure,
        isSuccess: isSuccess,
        shouldPoll: shouldPoll,
        failureInfo: failureInfo,
        failureTitle: failureTitle,
        failureHints: failureHints,
        failureCode: failureCode
    };
})();
