// TofFrameStalled 实现 —— 判据见 tof_stall_watch.h；边界由 test_tof_stall_watch.cc 锁定
#include "tof_stall_watch.h"

bool TofFrameStalled(int64_t now_us, int64_t last_frame_us, int64_t ready_since_us, int64_t guard_us,
                     int64_t stall_us) {
    if (last_frame_us <= 0) return false;              // 还没有帧：无从判断（启动早期）
    if (now_us < ready_since_us) return false;         // 时间回退（多来源时间戳交错）
    if (now_us < last_frame_us) return false;          // 帧时刻在未来：同样按时间回退处理
    if (now_us - ready_since_us < guard_us) return false;  // 就绪守卫期内不判
    return now_us - last_frame_us > stall_us;          // 严格大于：刚好等于门限不算
}
