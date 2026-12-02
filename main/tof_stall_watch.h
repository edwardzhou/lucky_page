#ifndef _TOF_STALL_WATCH_H_
#define _TOF_STALL_WATCH_H_

#include <cstdint>

/// VL53L0X「静默停滞」判据（**纯逻辑**，不碰硬件，可上片上单测宿主）
///
/// 为什么需要它（评审 2026-12-02-tof-stall-and-page-fix）：
///   VL53L0X 连续测距每 ~20 ms 出一帧（实测 22~50 帧/秒），每帧 GPIO1 都会拉低一次。
///   如果传感器被电源跌落/总线毛刺打进"不再测距"的状态：I2C 仍能应答（型号/参数都读得到），
///   但 GPIO1 不再产生下降沿 → 驱动收不到中断、帧数永久停住，既不会触发 I2C 失败降级，
///   也不会被"INT 常低自愈"覆盖（INT 其实是高的）→ 现场表现就是"页面距离永远不动、物体怎么晃都没反应"。
///   本函数给出可单测的判据：**就绪守卫期之后，距最近一帧超过 stall_us 没有任何新帧 = 停滞**。
///
/// @param now_us           当前时刻（µs，esp_timer_get_time）
/// @param last_frame_us    最近一次收到帧的时刻（µs；<=0 表示还没有帧）
/// @param ready_since_us   本次就绪时刻（µs）
/// @param guard_us         就绪后的守卫时长（µs）：刚启动的一小段不判（首帧/基线竞争）
/// @param stall_us         允许的最长无帧时长（µs）：严格大于才算停滞
/// @return true = 判为停滞，调用方应执行硬复位/重新初始化
bool TofFrameStalled(int64_t now_us, int64_t last_frame_us, int64_t ready_since_us, int64_t guard_us,
                     int64_t stall_us);

/// 出厂门限：1.5 s 无帧（约 30~75 帧）判停滞；就绪后 2 s 内不判
constexpr int64_t kTofStallUs = 1500 * 1000;
constexpr int64_t kTofStallGuardUs = 2000 * 1000;

#endif  // _TOF_STALL_WATCH_H_
