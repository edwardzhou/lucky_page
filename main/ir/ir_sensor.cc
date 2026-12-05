#include "ir/ir_sensor.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"   // esp_rom_delay_us（Monitor 的微秒级采样忙等）
#include "esp_timer.h"

#define TAG IrSensor::kLogTag

namespace {
// µs → 两段整数（"x.y"）：避免在事件路径上做浮点格式化
constexpr int64_t MsPart(int64_t us) { return us / 1000; }
constexpr int64_t MsTenth(int64_t us) { return (us % 1000) / 100; }
constexpr int64_t SecPart(int64_t us) { return us / 1000000; }
constexpr int64_t SecMs(int64_t us) { return (us / 1000) % 1000; }
}  // namespace

// ============================================================================
// ISR：只做「打时间戳 + 读电平 + 入队」+ 风暴保护。不做判定、不打日志（判定在任务里的纯逻辑状态机）。
// ============================================================================
void IRAM_ATTR IrSensor::Isr(void* arg) {
    auto* self = static_cast<IrSensor*>(arg);
    const int64_t now = esp_timer_get_time();
    self->raw_edges_.fetch_add(1, std::memory_order_relaxed);

    // 风暴保护：10 ms 窗口内 ≥ 150 个沿（≥ 15 kHz 持续）→ 关中断退避。
    // 真机依据（2026-11-28）：悬浮/振荡的输入脚产生 24~38 kHz 边沿，白耗 ~20% CPU。
    // 用滑动窗口而不是"连续 N 个密沿"：噪声里常有间歇，连续计数会被打断（真机 38 kHz 下 0 次触发）。
    if (now - self->win_start_us_ >= kStormWindowUs) {
        self->win_start_us_ = now;
        self->win_edges_ = 0;
    }
    if (++self->win_edges_ >= self->chatter_edges_.load(std::memory_order_relaxed)) {
        self->win_edges_ = 0;
        self->win_start_us_ = now;
        self->storms_.fetch_add(1, std::memory_order_relaxed);
        // 线路在抖（物体边缘的比较器振荡 / 悬浮输入）：关边沿中断、切 1 ms 轮询跟踪（PollCb）。
        // esp_timer_start_periodic 可在 ISR 调用；已在跑时返回 INVALID_STATE，忽略即可。
        gpio_intr_disable(IR_OBSTACLE_GPIO);
        if (esp_timer_start_periodic(self->poll_timer_, kPollPeriodUs) != ESP_OK &&
            esp_timer_is_active(self->poll_timer_) == false) {
            self->poll_start_errs_.fetch_add(1, std::memory_order_relaxed);   // 诊断：启动失败且未在跑
        }
        // 关中断前补一个"畅通"沿：否则最后一个低沿会把状态机留在"待确认"，轮询沿到来前 tick 按"仍遮挡"
        // 确认（真机踩到：每次风暴反而造出一个假计数）。轮询 1 ms 内会把真实电平补回去，至多一个毛刺/空隙。
        Edge bail{now, 0};
        BaseType_t woken = pdFALSE;
        (void)xQueueSendFromISR(self->queue_, &bail, &woken);
        if (woken == pdTRUE) portYIELD_FROM_ISR();
        return;
    }

    Edge e;
    e.t_us = now;
    // gpio_get_level 是寄存器直读，可在 ISR 调用
    e.blocked = (gpio_get_level(IR_OBSTACLE_GPIO) == IR_OBSTACLE_BLOCKED_LEVEL) ? 1 : 0;
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(self->queue_, &e, &woken) != pdTRUE) {
        // 队列满（任务被卡）：丢弃并计数，任务侧会重读电平自愈
        self->overflow_.fetch_add(1, std::memory_order_relaxed);
    }
    if (woken == pdTRUE) portYIELD_FROM_ISR();
}

bool IrSensor::PollingLocked() const {
    if (mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool p = polling_;
    xSemaphoreGive(mutex_);
    return p;
}

bool IrSensor::LevelBlocked() const {
    return gpio_get_level(IR_OBSTACLE_GPIO) == IR_OBSTACLE_BLOCKED_LEVEL;
}

// ============================================================================
// 启动 / 回收
// ============================================================================
bool IrSensor::Start(const IrDetectParams& params) {
    if (ready_.load()) return true;

    // 输入 + 内部上拉：模块是推挽输出时上拉无影响；模块未接/断线时引脚恒为高 = 畅通，
    // 不会悬空乱跳误计（遮挡=低）。双沿中断：前沿计数、后沿判空隙/结束，都要微秒级时刻。
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << IR_OBSTACLE_GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type = GPIO_INTR_ANYEDGE;
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d 配置失败: %s（红外计数不可用，不影响抽奖/打印）",
                 (int)IR_OBSTACLE_GPIO, esp_err_to_name(err));
        return false;
    }
    // GPIO ISR 服务全局只能装一次；以太网 W5500（S3-ETH 板）也可能装过 → 容忍 INVALID_STATE
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "GPIO ISR 服务安装失败: %s（红外计数不可用）", esp_err_to_name(err));
        return false;
    }
    queue_ = xQueueCreate(kQueueLen, sizeof(Edge));
    mutex_ = xSemaphoreCreateMutex();
    if (queue_ == nullptr || mutex_ == nullptr) {
        ESP_LOGW(TAG, "红外计数队列/互斥锁创建失败（内存不足；红外计数不可用）");
        Teardown();
        return false;
    }
    // 抖动轮询定时器（1 ms 周期；由 ISR 在"边沿过密"时启动、PollCb 在 quiet 时停止）
    esp_timer_create_args_t timer_args = {};
    timer_args.callback = &IrSensor::PollCb;
    timer_args.arg = this;
    timer_args.dispatch_method = ESP_TIMER_TASK;
    timer_args.name = "ir_poll";
    if (esp_timer_create(&timer_args, &poll_timer_) != ESP_OK) {
        ESP_LOGW(TAG, "抖动轮询定时器创建失败（红外计数不可用）");
        Teardown();
        return false;
    }
    counter_.SetEventCallback([this](const IrPassEvent& ev) { Log(ev); });
    // 初始 7 项参数：Settings 里可能是继承自别的固件/手改的坏值 → 整体校验，非法回落出厂并告警
    chatter_edges_.store(kStormWindowEdges, std::memory_order_relaxed);
    noisy_poll_us_.store(kNoisyPollUs, std::memory_order_relaxed);
    filter_.SetParams(kClearConfirmUs, kQuietExitUs);
    if (IrAllParamsCheck(params) == IrAllParamIssue::kOk) {
        counter_.SetParams(params.min_block_us, params.gap_merge_us);
        (void)counter_.SetCooldownUs(params.cooldown_us);   // 已整体校验，这里必成功
        filter_.SetParams(params.clear_confirm_us, params.quiet_exit_us);
        chatter_edges_.store((uint32_t)params.chatter_edges, std::memory_order_relaxed);
        noisy_poll_us_.store(params.noisy_poll_us, std::memory_order_relaxed);
    } else {
        ESP_LOGW(TAG, "保存的红外参数非法（%s），回落出厂值", IrAllParamIssueText(IrAllParamsCheck(params)));
    }

    // 先起任务再挂中断：队列里的事件永远有消费者
    if (xTaskCreate(&IrSensor::TaskEntry, "ir_pass", kTaskStack, this, kTaskPrio, &task_) != pdPASS) {
        ESP_LOGW(TAG, "红外计数任务创建失败（内存不足；红外计数不可用）");
        Teardown();
        return false;
    }
    err = gpio_isr_handler_add(IR_OBSTACLE_GPIO, &IrSensor::Isr, this);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "GPIO%d 中断注册失败: %s（红外计数不可用）", (int)IR_OBSTACLE_GPIO,
                 esp_err_to_name(err));
        Teardown();
        return false;
    }
    handler_added_ = true;
    // 基线：丢掉挂中断之前积累的沿，保证之后喂进状态机的每个事件都新于基线
    xQueueReset(queue_);
    counter_.SyncInitial(esp_timer_get_time(), LevelBlocked());

    ready_.store(true);
    const bool blocked_at_boot = counter_.Snapshot().state == IrPassState::kBlocked;
    ESP_LOGI(TAG,
             "红外避障模块就绪：GPIO%d，遮挡=%s，最短有效遮挡 %lld µs，空隙合并窗口 %lld ms，计数冷却 %lld ms，"
             "当前电平=%d（%s）",
             (int)IR_OBSTACLE_GPIO, IR_OBSTACLE_BLOCKED_LEVEL == 0 ? "低电平" : "高电平",
             (long long)counter_.min_block_us(), (long long)(counter_.gap_merge_us() / 1000),
             (long long)(counter_.cooldown_us() / 1000),
             gpio_get_level(IR_OBSTACLE_GPIO), blocked_at_boot ? "被遮挡" : "畅通");
    if (blocked_at_boot) {
        ESP_LOGW(TAG, "开机时光束已被遮挡：等它恢复畅通，这一次不计（序号 0）");
    }
    return true;
}

void IrSensor::Teardown() {
    ready_.store(false);
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    // 只有真的注册过才 remove（未装 ISR 服务时调用会返回错误）
    if (handler_added_) {
        gpio_intr_enable(IR_OBSTACLE_GPIO);   // 可能正处于风暴退避/自检的关中断状态
        gpio_isr_handler_remove(IR_OBSTACLE_GPIO);
        handler_added_ = false;
    }
    if (poll_timer_ != nullptr) {
        esp_timer_stop(poll_timer_);
        esp_timer_delete(poll_timer_);
        poll_timer_ = nullptr;
    }
    if (queue_ != nullptr) {
        vQueueDelete(queue_);
        queue_ = nullptr;
    }
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

IrSensor::~IrSensor() { Teardown(); }

// ============================================================================
// 抖动轮询（esp_timer 任务，1 ms 周期）：线路在抖时不关中断等死，而是把忽低忽高归纳成
// 确定的遮挡/畅通喂给同一个状态机；线路安静（连续畅通 ≥20 ms）后退出、回到中断模式。
// ============================================================================
void IrSensor::PollCb(void* arg) {
    auto* self = static_cast<IrSensor*>(arg);
    if (self->poll_timer_ == nullptr || !self->ready_.load()) return;   // 已回收
    if (self->injecting_.load()) return;                                // 自检进行中：由 EndInjection 恢复
    self->poll_cbs_.fetch_add(1, std::memory_order_relaxed);
    const int64_t now = esp_timer_get_time();
    bool entered = false;
    IrChatterFilter::Out out{false, false, false};
    {
        xSemaphoreTake(self->mutex_, portMAX_DELAY);
        if (!self->polling_) {
            self->polling_ = true;
            self->filter_.Reset(now);          // ISR 已补了"畅通"沿：按畅通起步
            entered = true;
        }
        out = self->filter_.OnSample(self->LevelBlocked(), now);
        // 输入异常判定：轮询中 5 s 没有一次"确认畅通"（真悬浮脚永远不会有 3 ms 高）
        const bool noisy = (now - self->filter_.last_clear_us()) >= self->noisy_poll_us_.load(std::memory_order_relaxed);
        xSemaphoreGive(self->mutex_);
        if (noisy && !self->noisy_.load()) {
            self->noisy_.store(true);
            self->noisy_cnt_ = 0;
            ESP_LOGW(TAG,
                     "GPIO%d 输入信号异常：线路持续抖动 ≥5 s 没有一次 3 ms 畅通。此时计数不可信 —— "
                     "引脚悬浮/模块未供电/比较器一直振荡？检查模块供电与接线；OUT 为开漏输出时加 10kΩ 上拉到 3V3",
                     (int)IR_OBSTACLE_GPIO);
        } else if (self->noisy_.load() && out.clear_confirmed) {
            self->noisy_.store(false);
            self->noisy_cnt_ = 0;
            ESP_LOGI(TAG, "GPIO%d 输入信号恢复正常（已确认畅通）", (int)IR_OBSTACLE_GPIO);
        }
        if (out.quiet) self->polling_ = false;   // 退出轮询（锁内改；下面锁外停定时器/开中断）
    }
    // 进入轮询是正常事件（物体边缘抖动）：INFO 且限频，不报"检查供电/接线"
    const uint32_t n = self->storms_.load();
    if (entered && (n <= 3 || n % 100 == 0)) {
        ESP_LOGI(TAG, "GPIO%d 边沿过密 → 切换 1 ms 轮询跟踪（第 %u 次；物体边缘抖动属正常，线路安静后自动回到中断）",
                 (int)IR_OBSTACLE_GPIO, n);
    }
    const Edge e{now, static_cast<uint8_t>(out.blocked ? 1 : 0)};
    if (xQueueSend(self->queue_, &e, 0) != pdTRUE) self->overflow_.fetch_add(1, std::memory_order_relaxed);
    if (out.quiet && !self->injecting_.load() && self->handler_added_) {
        esp_timer_stop(self->poll_timer_);
        gpio_intr_enable(IR_OBSTACLE_GPIO);
        self->poll_exits_.fetch_add(1, std::memory_order_relaxed);
    }
}
// ============================================================================
// 任务：队列 → 状态机；到期 → 状态机；每秒 → 边沿率
// ============================================================================
void IrSensor::TaskEntry(void* arg) { static_cast<IrSensor*>(arg)->TaskLoop(); }

void IrSensor::Handle(const Edge& e) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    counter_.OnEdge(e.t_us, e.blocked != 0);
    xSemaphoreGive(mutex_);
}

void IrSensor::Tick() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    counter_.OnTick(esp_timer_get_time());
    xSemaphoreGive(mutex_);
}

void IrSensor::SampleEdgeRate() {
    const int64_t now = esp_timer_get_time();
    if (rate_last_us_ == 0) {
        rate_last_us_ = now;
        rate_last_edges_ = raw_edges_.load();
        return;
    }
    const int64_t dt = now - rate_last_us_;
    if (dt < 1000000) return;
    const int64_t rate = (raw_edges_.load() - rate_last_edges_) * 1000000 / dt;
    edge_rate_.store(rate);
    // 只看中断模式下的边沿率：2026-12-03 起"边沿过密"会切到轮询跟踪（物体边缘抖动属正常），
    // 轮询中的输入异常由 PollCb 按"5 s 没有一次确认畅通"判定，这里不再把进入轮询算作异常
    rate_last_us_ = now;
    rate_last_edges_ = raw_edges_.load();
    noisy_cnt_ = (rate >= kNoisyEdgeRate) ? noisy_cnt_ + 1 : 0;
    if (noisy_cnt_ >= 3 && !noisy_.load()) {
        noisy_.store(true);
        ESP_LOGW(TAG,
                 "GPIO%d 输入信号异常：边沿率 %lld/s（光束畅通时应接近 0），已持续 3 秒。"
                 "此时计数不可信 —— 引脚悬浮/模块未供电/比较器振荡？检查模块供电与接线；"
                 "OUT 为开漏输出时加 10kΩ 上拉到 3V3（串口 ir 看实时边沿率）",
                 (int)IR_OBSTACLE_GPIO, (long long)rate);
    } else if (noisy_.load() && rate < 100 && !PollingLocked()) {
        noisy_.store(false);
        noisy_cnt_ = 0;
        ESP_LOGI(TAG, "GPIO%d 输入信号恢复正常（边沿率 %lld/s）", (int)IR_OBSTACLE_GPIO,
                 (long long)rate);
    }
}

void IrSensor::TaskLoop() {
    Edge e;
    for (;;) {
        // ⓪ 每秒一次：边沿率与"输入异常"判定（本任务空闲时最多 1 s 醒一次，见下）
        SampleEdgeRate();

        // ① 先清空队列：同一批沿按时间戳顺序逐个喂入
        while (xQueueReceive(queue_, &e, 0) == pdTRUE) Handle(e);

        // ② 丢过事件 → 状态机里的"当前电平"可能已过期 → 重读一次
        //   （同电平重复事件在四个状态里都是空操作，所以这一步永远安全）
        if (overflow_.exchange(0, std::memory_order_relaxed) != 0) {
            // 轮询跟踪中读过滤器状态而不是原始电平（原始电平在抖，直接灌进状态机会被当毛刺/空隙）
            bool blocked;
            if (PollingLocked()) {
                xSemaphoreTake(mutex_, portMAX_DELAY);
                blocked = filter_.blocked();
                xSemaphoreGive(mutex_);
            } else {
                blocked = LevelBlocked();
            }
            const Edge sync{esp_timer_get_time(), static_cast<uint8_t>(blocked ? 1 : 0)};
            Handle(sync);
        }

        // ③ 下一个到期时刻（Pending 的 min_block / Clearing 的 gap_merge）
        bool has_deadline = false;
        int64_t wait_us = 0;
        {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const int64_t deadline = counter_.NextDeadlineUs();
            if (deadline >= 0) {
                has_deadline = true;
                wait_us = deadline - esp_timer_get_time();
            }
            xSemaphoreGive(mutex_);
        }
        // ⚠ 只有队列已清空（①已做）时 tick 的"仍遮挡"才可信：真机自检抓到 —— 清除沿还在队列里，
        //   tick 却按"仍遮挡"把 0.2 ms 的抖动确认成了 1.1 ms 的空隙
        if (has_deadline && wait_us < 0) {
            Tick();          // 已到期
            continue;
        }
        if (has_deadline && wait_us < 1000) {
            // 不足 1 ms 就到期：等一个 tick 再回到①（先清空队列，再由"已到期"分支 tick）
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        TickType_t ticks = pdMS_TO_TICKS(1000);   // 无到期时刻：最多等到下一秒采样点
        if (has_deadline) {
            // 向上取整到 1 ms。tick 晚到不影响判定：确认/结束都可由后来的沿精确补判
            const int64_t wait_ms = (wait_us + 999) / 1000;
            ticks = pdMS_TO_TICKS(static_cast<uint32_t>(wait_ms < 1000 ? wait_ms : 1000));
            if (ticks == 0) ticks = 1;
        }
        if (xQueueReceive(queue_, &e, ticks) == pdTRUE) {
            Handle(e);
        }
        // 超时不在这里 tick：回到①先清空队列，再由"已到期"分支处理
    }
}

// ============================================================================
// 事件 → 中文日志（状态机回调；在任务上下文、持有锁时被调）
// ============================================================================
void IrSensor::Log(const IrPassEvent& ev) {
    switch (ev.kind) {
        case IrPassEvent::Kind::kPassStart:
            ESP_LOGI(TAG, "物体经过 #%lld 开始（开机 %lld.%03lld s）", (long long)ev.pass_index,
                     (long long)SecPart(ev.now_us), (long long)SecMs(ev.now_us));
            break;
        case IrPassEvent::Kind::kPassEnd:
            if (ev.pass_index == 0) {
                ESP_LOGI(TAG, "开机前的遮挡已恢复畅通（持续 %lld.%01lld ms），未计数",
                         (long long)MsPart(ev.duration_us), (long long)MsTenth(ev.duration_us));
            } else {
                ESP_LOGI(TAG,
                         "物体 #%lld 结束：经过 %lld.%01lld ms（遮挡 %lld.%01lld ms），空隙 %d 个"
                         "（最大 %lld.%01lld ms），计数 = %lld",
                         (long long)ev.pass_index, (long long)MsPart(ev.duration_us),
                         (long long)MsTenth(ev.duration_us), (long long)MsPart(ev.blocked_total_us),
                         (long long)MsTenth(ev.blocked_total_us), ev.gaps,
                         (long long)MsPart(ev.max_gap_us), (long long)MsTenth(ev.max_gap_us),
                         (long long)counter_.Snapshot().count);
            }
            break;
        case IrPassEvent::Kind::kReblock:
            // 明细默认不打（一个翻滚的物体可能有几十次空隙）；`ir debug on` 打开
            ESP_LOGD(TAG, "物体 #%lld 空隙 %lld.%01lld ms 后再次遮挡（第 %d 个空隙）",
                     (long long)ev.pass_index, (long long)MsPart(ev.gap_us),
                     (long long)MsTenth(ev.gap_us), ev.gaps);
            break;
        case IrPassEvent::Kind::kSuppressed:
            // 冷却期内的新经过：不计数（上一次被确认的新经过开始不足 cooldown）。默认打 INFO：调冷却时要用它对照
            ESP_LOGI(TAG, "冷却期内的新经过被抑制（开机 %lld.%03lld s，持续 %lld.%01lld ms），不计数；累计抑制 %lld",
                     (long long)SecPart(ev.now_us), (long long)SecMs(ev.now_us), (long long)MsPart(ev.blocked_total_us),
                     (long long)MsTenth(ev.blocked_total_us), (long long)counter_.Snapshot().suppressed);
            break;
        case IrPassEvent::Kind::kGlitch:
            ESP_LOGD(TAG, "忽略 %lld µs 毛刺（开机 %lld.%03lld s）", (long long)ev.duration_us,
                     (long long)SecPart(ev.now_us), (long long)SecMs(ev.now_us));
            break;
        case IrPassEvent::Kind::kNone:
        default:
            break;
    }
}

// ============================================================================
// 对外：状态 / 清零 / 注入
// ============================================================================
IrSensor::IrStatus IrSensor::Status() const {
    IrStatus st;
    st.ready = ready_.load();
    st.pin = IR_OBSTACLE_GPIO;
    st.blocked_level = IR_OBSTACLE_BLOCKED_LEVEL;
    st.raw_edges = raw_edges_.load();
    st.edge_rate = edge_rate_.load();
    st.noisy = noisy_.load();
    st.storms = storms_.load();
    st.polling = PollingLocked();
    st.poll_cbs = poll_cbs_.load();
    st.poll_exits = poll_exits_.load();
    st.poll_start_errs = poll_start_errs_.load();
    st.queue_overflow = overflow_.load();
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        st.pass = counter_.Snapshot();
        st.min_block_us = counter_.min_block_us();
        st.gap_merge_us = counter_.gap_merge_us();
        st.cooldown_us = counter_.cooldown_us();
        xSemaphoreGive(mutex_);
    }
    if (st.ready) st.raw_level = gpio_get_level(IR_OBSTACLE_GPIO);
    if (task_ != nullptr) {
        st.stack_high_water =
            static_cast<unsigned>(uxTaskGetStackHighWaterMark(task_)) * sizeof(StackType_t);
    }
    return st;
}

IrLevelStats IrSensor::Monitor(int duration_ms, int period_us) const {
    IrLevelStatsAccum acc(period_us);
    if (!ready_.load() || duration_ms <= 0 || period_us <= 0) return acc.Finish();
    const int64_t t_end = esp_timer_get_time() + (int64_t)duration_ms * 1000;
    while (esp_timer_get_time() < t_end) {
        acc.Feed(gpio_get_level(IR_OBSTACLE_GPIO) == IR_OBSTACLE_BLOCKED_LEVEL);
        esp_rom_delay_us((uint32_t)period_us);
    }
    return acc.Finish();
}

void IrSensor::ResetCounter() {
    if (mutex_ == nullptr) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    counter_.Reset();
    xSemaphoreGive(mutex_);
}

bool IrSensor::ApplyParams(int64_t min_block_us, int64_t gap_merge_us, int64_t cooldown_us) {
    if (mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    // 冷却先校验后写：min/gap 写入失败时冷却也不会被改（三项要么全成、要么全不变）
    const bool cool_ok = cooldown_us >= kIrCooldownMinUs && cooldown_us <= kIrCooldownMaxUs;
    const bool ok = cool_ok && counter_.SetParams(min_block_us, gap_merge_us);
    if (ok) (void)counter_.SetCooldownUs(cooldown_us);   // 范围已校验，这里必成功
    xSemaphoreGive(mutex_);
    if (ok) {
        // 任务下一次算到期时刻就按新窗口；进行中的经过自然按新窗口收尾
        ESP_LOGI(TAG, "红外参数已更新：最短有效遮挡 %lld µs，空隙合并窗口 %lld ms，计数冷却 %lld ms",
                 (long long)min_block_us, (long long)(gap_merge_us / 1000), (long long)(cooldown_us / 1000));
    }
    return ok;
}

IrDetectParams IrSensor::DetectParams() const {
    IrDetectParams p;
    if (mutex_ == nullptr) return p;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    p.min_block_us = counter_.min_block_us();
    p.gap_merge_us = counter_.gap_merge_us();
    p.clear_confirm_us = filter_.clear_confirm_us();
    p.quiet_exit_us = filter_.quiet_us();
    p.cooldown_us = counter_.cooldown_us();
    xSemaphoreGive(mutex_);
    p.chatter_edges = chatter_edges_.load();
    p.noisy_poll_us = noisy_poll_us_.load();
    return p;
}

bool IrSensor::ApplyDetectParams(const IrDetectParams& p) {
    const IrAllParamIssue issue = IrAllParamsCheck(p);
    if (issue != IrAllParamIssue::kOk || mutex_ == nullptr) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    (void)counter_.SetParams(p.min_block_us, p.gap_merge_us);   // 已整体校验，这里必成功
    (void)counter_.SetCooldownUs(p.cooldown_us);
    filter_.SetParams(p.clear_confirm_us, p.quiet_exit_us);
    xSemaphoreGive(mutex_);
    chatter_edges_.store((uint32_t)p.chatter_edges, std::memory_order_relaxed);
    noisy_poll_us_.store(p.noisy_poll_us, std::memory_order_relaxed);
    ESP_LOGI(TAG, "红外参数已更新：最短遮挡 %lld µs，合并窗口 %lld ms，冷却 %lld ms，畅通确认 %lld µs，退出安静 %lld µs，"
                  "抖动门限 %lld 沿/10 ms，异常判定 %lld s",
             (long long)p.min_block_us, (long long)(p.gap_merge_us / 1000), (long long)(p.cooldown_us / 1000),
             (long long)p.clear_confirm_us,
             (long long)p.quiet_exit_us, (long long)p.chatter_edges, (long long)(p.noisy_poll_us / 1000000));
    return true;
}

IrPassParams IrSensor::Params() const {
    IrPassParams p;
    if (mutex_ == nullptr) return p;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    p.min_block_us = counter_.min_block_us();
    p.gap_merge_us = counter_.gap_merge_us();
    p.cooldown_us = counter_.cooldown_us();
    xSemaphoreGive(mutex_);
    return p;
}

bool IrSensor::InjectLevel(bool blocked) {
    if (!ready_.load() || queue_ == nullptr) return false;
    // 与 ISR 同一条队列、同一时间基准：irsim 自检走的就是真实路径
    const Edge e{esp_timer_get_time(), static_cast<uint8_t>(blocked ? 1 : 0)};
    return xQueueSend(queue_, &e, 0) == pdTRUE;
}

bool IrSensor::BeginInjection() {
    if (!ready_.load() || queue_ == nullptr) return false;
    injecting_.store(true);                        // 先置位：之后到期的风暴退避不再重开中断
    vTaskDelay(pdMS_TO_TICKS(5));                  // 让**已在途**的退避回调先跑完（真机踩到：它在我们关中断之后又把中断打开，噪声漏进自检区间）
    gpio_intr_disable(IR_OBSTACLE_GPIO);           // 暂停真实中断：自检只看注入的波形
    if (poll_timer_ != nullptr) esp_timer_stop(poll_timer_);   // 轮询跟踪也停：自检期间不采样真实电平
    vTaskDelay(pdMS_TO_TICKS(2));                  // 让已在途的沿被任务消费完
    xQueueReset(queue_);                           // 丢掉积压的真实沿
    xSemaphoreTake(mutex_, portMAX_DELAY);
    counter_.SyncInitial(esp_timer_get_time(), false);   // 从"畅通"起步；计数保留
    polling_ = false;
    xSemaphoreGive(mutex_);
    return true;
}

void IrSensor::EndInjection() {
    if (!ready_.load() || queue_ == nullptr) return;
    vTaskDelay(pdMS_TO_TICKS(5));                  // 让注入的尾沿先被消费
    injecting_.store(false);
    if (handler_added_) gpio_intr_enable(IR_OBSTACLE_GPIO);
    // 重读一次真实电平（若线路仍在抖，ISR 会再次切到轮询跟踪）
    const Edge sync{esp_timer_get_time(), static_cast<uint8_t>(LevelBlocked() ? 1 : 0)};
    xQueueSend(queue_, &sync, 0);
}
