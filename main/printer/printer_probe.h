// printer_probe.h —— 打印机"有没有信号"的判定**纯逻辑**（不碰硬件，可上单测宿主）
//
// 口径沿用串口 pprobe 的真机经验：发 DLE EOT 1 / GS r 1 后回读——
//   0 字节 = 无应答（没接 / 没上电 / RX 接错）；1～4 字节 = 短应答（在线）；>4 字节 = 悬空 RX 的线噪（不算在线）。
// 设计 specs/2026-12-02-printer-presence.md §3。
#pragma once

#include <cstdint>

namespace probe {

enum class Probe : int {
    kSilent = 0,    ///< 无应答
    kPresent = 1,   ///< 短应答：打印机在线
    kNoise = 2,     ///< 大段线噪：RX 悬空，不是打印机应答
};

/// 单条命令的回读字节数 → 判定（负数 = 读错误，按无应答）
Probe Verdict(int got_bytes);

/// 两条命令的结果合并：在线 > 线噪 > 无应答（任一在线即在线；否则任一线噪即线噪）
Probe Combine(Probe a, Probe b);

/// 只有"在线"才算有信号
inline bool Online(Probe v) { return v == Probe::kPresent; }

/// PrinterService 门禁：服务就绪 && present != -1。present：1 在线 / 0 探测中（允许入队）/ -1 无信号（禁用）
inline bool PrintingEnabled(bool ready, int present) { return ready && present != -1; }

}  // namespace probe
