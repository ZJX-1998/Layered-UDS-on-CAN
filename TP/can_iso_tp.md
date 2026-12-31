# CAN ISO-TP 库代码审查与评估报告

> 审查对象：`TP.zip`（包含 `can_iso_tp/can_iso_tp.c`、`can_iso_tp/can_iso_tp.h`、`can_iso_tp/can_iso_tp_private.h`、`tp_lock/tp_lock.c`、`tp_lock/tp_lock.h`）

## 总体评价

整体架构（单总线 Manager 调度、事件队列、显式 ABI 检查、微秒级时间戳与诊断统计）在同类嵌入式/上位机 TP 库中完成度较高，但**并非“完美实现”**——存在若干协议边界 BUG、状态粘滞问题以及寻址模式缺失。

---

## 一、TP 层参数实现评估

| 参数 / 机制 | 实现状态 | 评价与细节 |
| :--- | :--- | :--- |
| **`N_As` / `N_Ar` / `N_Bs` / `N_Br` / `N_Cs` / `N_Cr`** | 基本完整 | 均以 `uint16_t`（ms）建模并参与截止时间计算与统计；`can_iso_tp_check_timing_budget` 还提供了 90% 裕量检查。 |
| **`FC_BS`（BlockSize）** | 基本完整 | 接收侧按 `FC_BS` 触发流控，发送侧 `0` 表示无限制块传输。 |
| **`STmin`** | 部分完整 | 支持 `0x00~0x7F`（ms）与 `0xF1~0xF9`（100~900 µs）；保留值回退到 `127 ms`，但存在**粘滞 BUG**（见下文）。 |
| **`N_WFTmax`** | 侧重接收端 | 接收端有 `wait_frames_confirmed` 限制与 `N_WFT_OVRN`；发送端注释明确不计数 FC.WAIT（符合部分解释，但面对异常 ECU 缺少兜底上限）。 |
| **Padding 策略** | 较完整 | 发送支持补 8 / 优化长度，接收支持校验长度与填充字节内容。 |
| **`submit_timeout_ms` / `functional_N_As` / `FC_WAIT_interval`** | 扩展参数 | 属于工程化增强参数，非 ISO 15765-2 线缆参数，但与状态机联动较复杂。 |

---

## 二、发现的 BUG 与风险清单

### 1. 高危 / 协议解码 BUG
* **CAN FD 首帧（FF）长度校验过严（`rx_decode_first_frame`）**：校验 `total_len` 时对非 8 字节帧使用了 `frame_len - 1u` 作为下界比较，在 CAN FD 场景下会把合法的短载荷首帧误判为非法并丢弃。
* **发送侧 `peer_stmin_reserved` 状态粘滞（`tx_on_flow_control`）**：一旦对端在某条 `FC.CTS` 中发出保留 `STmin`，`tx->peer_stmin_reserved` 会被置 `1` 且后续不再清零，导致后续即使收到合法 `STmin` 也会一直按 `127 ms` 发送。
* **CAN FD 流控帧 DLC 限制过死（`tx_on_flow_control`）**：对 FC 帧直接限制 `len <= 8`；若对端在 CAN FD 上将 FC 填充到更大 DLC，会被计入 `ignored_pdus` 并丢弃。

### 2. 并发与生命周期风险
* **销毁/检查路径无锁读取状态（`can_iso_tp_manager_destroy` 等）**：在 `event_owner_active` / 通道状态检查时存在锁外读取，在多线程或开启 Sanitizer（TSAN/UBSan）的构建下属于数据竞争隐患。
* **`tp_lock` 语义分裂**：桌面端使用互斥锁（`SRWLOCK` / `pthread_mutex_t`），MCU 端走关中断临界区；若上层在回调或调度路径混用阻塞/ISR 上下文，容易出现死锁或重入风险。

### 3. 工程健壮性细节
* **早期 FC / 早期 CF 延迟确认路径极复杂**：`early_fc_*` 与 `deferred_rx_result` 在乱序时间戳、重传确认或 `N_Bs` 边界上分支极多，建议用定向状态机单元测试覆盖（尤其是 `FC.WAIT` 链与 `N_Cr` 叠加场景）。

---

## 三、ISO 15765-2 协议符合性评估

* **符合项**：标准/扩展 CAN ID 区分、SF（短格式与 FD 转义格式）、FF（12-bit 与 32-bit `FF_DL`）、CF 序号回绕（`0x0~0xF`）、`FC.CTS/WAIT/OVFLW` 基本流转、缓冲区超限回复 `FC.OVFLW`。
* **不符合 / 未实现项**：
  1. **寻址模式单一**：仅实现 **Normal addressing**（固定物理 TX/RX ID + 功能寻址 SF）；缺少 **Extended addressing**（首字节 `N_AI`）、**Mixed addressing** 及多接收方复用路由。
  2. **DLC 与填充组合边界**：FD 模式下发送/接收填充策略与 ISO 15765-2 推荐的 DLC 映射表在极端长度组合上仍需对照 CANoe/诊断仪做抓包验证。

---

## 四、命名规则优化建议

1. **全局/跨模块命名冲突清理**：
   * `tp_lock.h` 中的 `cpu_status_t` 缺少命名空间前缀，建议改为 `tp_cpu_status_t`；目录/模块名 `tp_lock` 建议明确为 `can_iso_tp_lock`（或与 `can_iso_tp_` 统一前缀）。
2. **统一大小写风格**：
   * 公开结构体与字段目前混用了 `N_As`、`TX_DLC`、`FC_BS`、`FC_WAIT_interval`、`rx_buffer_capacity`；建议对外统一为 `snake_case`（如 `tx_dlc`、`fc_bs`、`n_as_ms`），并在注释中显式带单位（`_ms` / `_us`）。
3. **区分“线缆参数”与“调度/诊断参数”**：
   * `submit_timeout_ms`、`retry_interval_us`、`priority_burst_limit` 建议在子结构体或文档前缀上与协议定时器明确区分，降低误配概率。

---

## 五、验证与修复建议顺序

1. **优先处理：修复协议解码与状态粘滞**
   * 修正 `rx_decode_first_frame` 的长度下界判断，并在收到合法 `STmin` 的 `FC.CTS` 时复位 `peer_stmin_reserved`。
   * *验证方法：* 使用 12-bit/32-bit FF 与连续变更 `STmin` 的回环用例验证，不再出现误丢帧或速率锁死。
2. **协议联调：补齐 FD 流控帧 DLC 兼容**
   * 放宽 FC 长度校验以兼容合法填充的 FD 帧，同时保留非法长度/填充内容校验开关。
   * *验证方法：* 诊断仪发送带填充的 FC 帧时，`ignored_pdus` 不再递增。
3. **重构收尾：收敛锁与命名规范**
   * 为 `tp_lock` 符号加前缀、统一配置字段命名与单位后缀，并在 CI 中启用 UBSan/TSAN 跑并发队列压测。
   * *验证方法：* 连续多通道收发 + 主动 `abort` + 销毁流程在 Sanitizer 下零告警。