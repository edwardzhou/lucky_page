#ifndef _IR_CHATTER_FILTER_H_
#define _IR_CHATTER_FILTER_H_

#include <cstdint>

/// 红外"抖动轮询跟踪"纯逻辑（串口 `ir` 的 polling 状态 / 驱动 PollCb 用；可上单测宿主）。
///
/// 背景：真实物体边缘让 LM393 比较器在阈值附近振荡（部分遮挡 = 模拟量停在阈值附近，无回差）。
/// 旧方案"边沿过密就关中断退避"会把整段真实遮挡丢掉。新方案：抖动期间改为 **1 ms 轮询**，
/// 用本类把"忽低忽高"的原始电平归纳成确定的遮挡/畅通：
///   - **任意一个遮挡电平样本 → 判遮挡**（抖动 = 物体在光束里）；
///   - **从首个高样本起连续 ≥ `clear_confirm_us` 高 → 确认畅通**（实测抖动空隙 ≤ 0.5 ms，出厂 3 ms）；
///   - **连续畅通 ≥ `quiet_us` → quiet**：线路已稳，调用方可退出轮询、回到中断模式。
///
/// 时间一律微秒（设备上直接用 `esp_timer_get_time()`）；时长从"首个高样本"起算，
/// 所以 1 ms 轮询下实际要 4 个连续高样本才确认畅通（距最后一个低样本 4 ms）。
class IrChatterFilter {
public:
    struct Out {
        bool blocked;          ///< 当前应喂给状态机的电平（遮挡 = true）
        bool quiet;            ///< 已连续畅通 ≥ quiet_us（可退出轮询）
        bool clear_confirmed;  ///< 本样本刚把一段遮挡确认为"畅通结束"（只在该样本为 true）
    };

    IrChatterFilter(int64_t clear_confirm_us, int64_t quiet_us)
        : clear_confirm_us_(clear_confirm_us < 0 ? 0 : clear_confirm_us),
          quiet_us_(quiet_us < 0 ? 0 : quiet_us) {}

    /// 运行期改参数（网页「检测参数」）；不重置当前状态，下一样本起按新时长判定。
    /// 调用方负责先过 IrAllParamsCheck（clear ≤ quiet）；这里只做负数兜底。
    void SetParams(int64_t clear_confirm_us, int64_t quiet_us) {
        clear_confirm_us_ = clear_confirm_us < 0 ? 0 : clear_confirm_us;
        quiet_us_ = quiet_us < 0 ? 0 : quiet_us;
    }
    int64_t clear_confirm_us() const { return clear_confirm_us_; }
    int64_t quiet_us() const { return quiet_us_; }

    /// 进入轮询时调用：线路按"畅通"起步，`last_clear_us()` = now。
    void Reset(int64_t now_us) {
        blocked_ = false;
        high_since_us_ = -1;
        last_clear_us_ = now_us;
    }

    Out OnSample(bool level_blocked, int64_t now_us);

    bool blocked() const { return blocked_; }

    /// 最近一次"确认畅通"的时刻。轮询期间它不前进 = 线路一直在抖（悬浮/坏模块的判据，
    /// 真物体不会 5 秒里没有一次 3 ms 畅通）。
    int64_t last_clear_us() const { return last_clear_us_; }

private:
    int64_t clear_confirm_us_;
    int64_t quiet_us_;
    bool blocked_ = false;
    int64_t high_since_us_ = -1;   ///< 连续高电平的首个样本时刻（-1 = 当前不在高段）
    int64_t last_clear_us_ = 0;
};

#endif  // _IR_CHATTER_FILTER_H_
