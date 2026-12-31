# CAN ISO-TP — Manager V9.1.0 (ABI 10)

本版本以已验证的 ISO_TP_Optimized_V9.zip 为基线，进行可读性重构。目标仍为 PC Tester / UDS 刷写上位机：TP、UDS、DL 完全独立；协议逻辑、参数、状态机、调度及停机机制不变。核心按职责拆为 8 个 C 文件，共享内联函数与内部接口在 can_iso_tp_internal.h，public API 在 can_iso_tp.h。Win32 公共 DLL 函数和回调统一使用 __stdcall；因此 ABI 从 9 升为 10，旧 Cdecl 调用者需重新编译/调整 P/Invoke。保留 C 缩进、英文注释和公共服务原语名称。

- [架构与完整接口说明](docs/ARCHITECTURE.md)
- [上位机分层与公开接口](docs/TP_Interface_Architecture.svg)
- [核心模块与事件处理路径](docs/TP_Core_Architecture.svg)
- [实际测试报告](tests/TEST_RESULTS.txt)

## BCM 刷写链路

本次更新复用 TP ABI 10，TP 核心无修改。物理 Link 负责 34、36、37 等诊断数据的分段、重组和流控。功能 Link 使用独立的单帧发送路径，承载手动功能请求及并发 3E 80。Classic CAN 下功能请求最多 7 个 UDS 字节。响应仍通过选中客户端的物理 Link 上报。

应用层的 36 块序号与 ISO-TP 连续帧序号相互独立。功能发送确认超时使用 FunctionalNAs，设为 0 时沿用 NAs。P3 和 S3 由 UDS 层管理。参见 [BCM 刷写说明](../Application/BcmFlash.md) 以及 `UDS/tests/test_tp_integration.c` 的虚拟总线测试。

## 1. 架构

    Application / UDS Client (P2, P2*, S3, NRC, service scheduling)
                        |
                   N_USData services
                        |
      CAN TP Manager -- Event FIFO / monotonic clock / lock / scheduler
             /                  |                   \
     physical link A     physical link B       functional-only SF
        TX / RX             TX / RX              functional TX
             \                  |                  /
         L_Data_request / indication / confirm (token, optional timestamp)
                        |
                     CAN DL

每个 CAN 总线有一个 Manager，每个 Link 拥有独立 TX/RX 状态；功能-only Link 无物理上下文、无多帧接收 buffer。可同时传输多个 ECU 的物理多帧数据，以及独立功能寻址 SF。TP 不解释 SID，不生成 TesterPresent，不管理诊断会话；上层决定 3E80 周期。ECU 是否允许特定并行业务仍需实车或台架验证。

支持 Normal Addressing（11/29 bit ID）、人工配置 Normal Fixed Addressing、Classical CAN 与 CAN FD、12/32 bit FF_DL、SF/FF/CF/FC、全双工、多逻辑通道。按需求**不实现 Extended Addressing、Mixed Addressing、功能寻址接收**。不声称实现完整 AUTOSAR BSW 或全部 ISO profile。

## 2. V9 修改重点（包含 V8 已有改进）

### 2.1 PC 专用工作线程与停止协议

- `TP_DISPATCH_INLINE`（零初始化值）：与 V7 事件处理策略相同，首个空闲生产者可同步成为 owner；适用于无需固定线程的 C 集成。
- `TP_DISPATCH_PROCESS_ONLY`：推荐 PC DLL 使用。N_USData、L_Data 和 abort 入口仅复制事件、保留发送请求和唤醒，不在生产者线程执行协议回调。只有调用 `can_iso_tp_manager_process()` 的指定原生线程成为 owner。时钟及可选 wake_worker 是例外，可能在生产者上下文执行；wake 信号必须可锁存且快速、非阻塞，不执行 process，不等待 TP。
- process-only 下先处理已入队事件，再采样新时钟处理 catch-up poll；即使 FIFO 已满也无需再占用 poll 槽。get_next_deadline_us 返回绝对微秒时间：0 表示立即处理，UINT64_MAX 表示无工作，BUSY 表示 owner 活动。事件新到时必须唤醒，防止睡过新期限。
- `can_iso_tp_manager_request_stop(manager, mode, timeout_ms)`：线程安全，不占 FIFO 槽。两种模式都拒绝新业务并取消已受理的 N-SDU，各上层通知恰好一次，不撤回 DL 已受理的帧。
  - `TP_STOP_IMMEDIATE`：完成 TP 取消后进入 STOPPED，不等待发送确认。
  - `TP_STOP_DRAIN`：非零 timeout_ms，是从首次 stop 请求起的本机停机预算，不是 ISO-TP 参数。取消 N-SDU 后进入 STOP_DRAINING，继续消费匹配的 DL 确认。待确认归零或预算届满进入 STOPPED；若超时计入 stop_timeouts。重复 DRAIN 不延长预算，IMMEDIATE 可以升级为立即停止。DRAIN 不等于继续完成业务刷写。
  - process-only 必须继续运行 worker 直至 STOPPED；无 wake_worker 时应用自行轮询。回调必须快速、不能阻塞 owner，停机预算不能强制打断阻塞中的 DL/上层回调。
- `can_iso_tp_manager_destroy()`：两种模式均要求 STOPPED，且待确认数量为零；否则返回 BUSY。调用时所有 API 生产者、worker 和 DL 回调必须停止并 join，不能与 destroy 并发。若 DL 已关闭且确认不会再产生任何回调，可用 `can_iso_tp_manager_dl_quiesced(manager)` 释放尚未确认的义务；此接口不是伪造成功确认，计入 dl_abandoned_confirmations。
- **独立 DL 确认登记表**：每个被 DL 受理的 CAN 帧保留 token、原 frame、所属 link、请求时刻。登记发生在 DL 回调前，以支持同步确认。正常、超时、abort、stop 或关键 FIFO 丢失均保留物理义务，直到合法匹配确认或显式 quiesce；迟到确认不会恢复业务。合法确认即使 FIFO 已满也从登记表退休，状态机按原 fail-closed 处理，不能重复交付该物理确认。STOPPED 后匹配确认返回 OK，无匹配项返回 STOPPED。调用者需保证 DL 只为实际受理帧回调一次（含失败确认）。
- 登记表默认 608 项（3 × 32 channels + 512 events），静态有界存储，token 索引直接定位，分配在冲突时找空项。耗尽时采用 BUSY/backpressure，由既有本地发送预算限制重试，不覆盖旧 token。通过 ISO_TP_MAX_PENDING_DL 调整容量；默认值随首次 CMake configure 时的编译容量计算（已有 CMake cache 时需显式调整）。
- 每个 Manager 的诊断线程共享同一原生时钟。新增 examples/tp_pc_worker.c/.h：Windows 自动复位事件 + waitable timer（首先尝试高分辨率，失败退回普通 timer）、Linux pthread 单调条件变量。此模块是可选集成示例，未加入 TP 核心。用户上位机可将其纳入 DLL；OS 定时仍非硬实时，不保证每个微秒级 STmin 如期发送。

### 2.2 V8 配置和异常分类

配置按 address、callbacks、timing、flow_control、padding、scheduler 职责划分；公开 ABI=10，旧结构不能混用。所有时间配置明确单位，STmin 使用原始编码 stmin_code，标准服务原语名称保持不变。tp_cpu_status_t 取代 cpu_status_t；核心严格编译检查已消除窄化告警。

- 本地 FF_DL 超过 RX buffer 时立即通过 report_error(TP_DETAIL_RX_BUFFER_OVERFLOW) 通知并增加 rx_buffer_overflows，仍正常发送 FC.OVFLW。没有 FF indication，不伪造接收成功/标准 N_BUFFER_OVFLW（后者只用于发送端收到对端 FC.OVFLW）。若 FC 发送失败则另报 TP_DETAIL_FC_FAILED。上层可以按通道立即结束当前诊断事务。
- ignored_pdus 为 malformed PDU 总数；invalid_pci、invalid_sf_dl、invalid_ff_dl、invalid_cf_length、invalid_fc_length、invalid_padding 为互斥原因计数。wrong_sequence_number、invalid_flow_status 为实际触发协议错误的单独计数；reserved_stmin_received 记录有效处理的保留 STmin CTS。拒绝的无关 CAN ID 不属于 malformed PDU。普通非法帧只计数，不触发高频业务回调。
- FIFO 默认 512、逻辑通道默认 32。持续拥塞导致关键 RX/confirm 丢失时保留 fail-closed 全 Manager 恢复；普通请求队列满返回 QUEUE_FULL，并不悄悄丢弃。stop 优先且无需队列空间。故障快照在锁内取得，避免恢复回调期间无锁读取并发写入的 fault。
- 不修改经典 CAN 32-bit FF_DL、FD FF 最小长度、标准 FC 优化/8 字节长度、保留 STmin 当前分段传输期间 127 ms、对端 WAIT 无限重载 N_Bs、本地 WFTmax 语义。

### 2.3 V9 标准与设备互操作、诊断和 ABI

- 保留 32-bit FF_DL（包括 Classic CAN）及 RX_DL 对应的最小 FF_DL 检查；保留 STmin 保留编码在当前分段传输剩余期间采用 127 ms 的规则，不将审查中对这些行为的误判作为缺陷修复。
- `padding.rx_fc_mode` 默认为 `TP_RX_FC_STANDARD`，保持标准 FC 长度策略；`TP_RX_FC_ALLOW_FD_PADDING` 可接收 12..64 字节合法 DLC 的 FD FC，仅用于个别设备互操作，不改变 TX FC，不影响 Classic CAN，不覆盖 REQUIRE_OPTIMIZED 或内容校验。计入 extended_fc_padding_received。
- 帧构造先验证合法长度及 DLC、再进行相关拷贝/填充，异常内部构造通过 TP_DETAIL_INTERNAL 报告，避免将非法帧交给 DL。
- `get_diagnostics` 和 `get_timing_stats` 在 owner 运行时也返回一致的已发布快照，每 32 次 owner 循环及释放 owner 时更新；owner 空闲直接复制当前值。snapshot_time_us 表示快照时间，可能滞后，不是 API 调用时间或硬实时统计。不同 getter 的快照并不承诺为同一原子时刻。统计中区分 unexpected_fc/cf、stale_fc/cf、扩展 FC 和 DL 确认生命周期；时间戳交叠样本 duration=0 并单独记录 timestamp_overlap_samples。
- `can_iso_tp_get_abi_layout(type, &layout, sizeof(layout))` 返回各公开结构（TP_ABI_CAN_ID .. TP_ABI_INFO）编译实测的 sizeof、alignment、成员数量以及声明顺序的 offset/member_size。数组作为一个成员；结合 get_abi_info 检查 ABI=10、位宽、容量后再建立 P/Invoke 结构，不使用固定猜测的布局。

## 3. 保留的 V7/V8 协议行为

### 3.1 早到 FC.WAIT 链与 N_Bs

每次压缩早到 FC 之前均校验前一个 WAIT 与当前 FC 的时间差；记录第一个 FC 时间、后续间隔统计及不可撤销的超时标记。晚到 CTS/WAIT 不得覆盖已经发生的超时。对应 FF 或非最终块 CF 发送确认成功后，检查第一个 FC 是否满足实际确认后的 N_Bs、以及整条 WAIT 链。有效 WAIT 可以无限重载 N_Bs（不使用本地 N_WFTmax 限制接收 WAIT）；如果超过某一间隔，则最终报告 N_TIMEOUT_BS；前序确认失败则报告 N_ERROR。仍采用 O(1) 早到 FC 存储，不增加与 WAIT 数量相关的队列。

早到 CF 继续临时重组于 RX buffer；只有对应 CTS 成功确认后才报告成功/错误或准备下一 FC。保留最后有效 CF 的事件时间用于 N_Cr 或 N_Br，延迟确认不延长原期限。

### 3.2 本地受理预算与标准 A 类时间

- N_As / N_Ar / functional_N_As：从**被 DL 受理的那次 L_Data_request 调用入口**开始到真实对应的 L_Data_confirm。TP_DL_BUSY 未受理时不启动标准 A 类计时。TP_DL_OK 后以记录的该次入口作为 A 类时间基准；调用在 FIFO owner 内，重入确认将在随后处理。
- submit_timeout_ms：帧准备完成后至 DL 受理的本地预算；0 继承对应 A 类超时数值。BUSY 不重置本地期限。物理/功能 SF、FF、CF、FC 都受约束。CF/FC 仍同时受 N_Cs/N_Br 准备预算约束。DL 收到的最终 deadline_us 为本地受理期限/准备期限/本次 A 类期限的最小值，必须在实际提交边界检查。
- 本地受理超时返回原 N_TIMEOUT_A，并通过额外 TP_DETAIL_SUBMIT_TIMEOUT 区分。准备期限优先时返回 N_ERROR / TP_DETAIL_N_CS 或 TP_DETAIL_N_BR。
- TP_TIMER_PHYSICAL_SUBMIT / TP_TIMER_FC_SUBMIT / TP_TIMER_FUNCTIONAL_SUBMIT 独立统计实际已受理调用入口前的本地等待。标准 A 类统计不再把未受理的 BUSY 等待叠加进确认耗时。统计非硬件测量；取决于下层确认来源。预算从帧已准备开始，而不是给上层整个 N-SDU 请求设置完成期限；UDS 层负责事务超时。

V7 将 N_As、N_Ar 默认恢复为 ISO 15765-2:2024 Table 22 的名义 1000 ms，N_Bs/N_Cr 仍为 1000 ms。N_Br=100 ms、N_Cs=200 ms 是本地选定的性能预算，不是标准单独规定的超时常数。

可选配置检查 can_iso_tp_check_timing_budget() 对已知对端超时进行保守检查，使用严格的：
- N_Cs + N_As < 0.9 * peer N_Cr
- N_Br + N_Ar < 0.9 * peer N_Bs

以默认 1000 ms 超时上限计算，两个组合会产生 warning，因为实际性能预算并不等于协议超时上限。检查是充分的保守配置提示，不是标准认证或注册限制，不代表每次传输实际超限。需要更保守的本机 profile 时可设置 N_As=N_Ar=500 ms（例如本包示例），此时上述组合在 peer N_Bs=N_Cr=1000 ms 下为 700/600 ms。peer 超时传 0 表示未知，跳过对应组合检查。N_Cs < 127 ms 还产生 TP_TIMING_WARNING_CS_STMIN（可能无法满足合法的最大对端 STmin）；功能-only 通道跳过物理检查。

### 3.3 可选 DL 实际事件时间戳

原 L_Data_indication / L_Data_confirm 继续使用单调软件时钟在事件入队时采样。新增：

```c
can_iso_tp_manager_L_Data_indication_at(manager, &frame, rx_timestamp_us);
can_iso_tp_manager_L_Data_confirm_at(manager, &frame, error, token, tx_timestamp_us);
//对应 Link 入口也有 _at 后缀。
```

- timestamp_us 需要与 Manager 的 get_time_us 共享微秒单位、单调 epoch，不得晚于入队时刻。硬件时钟与 QPC/软件时钟不共享 epoch 时必须先做可靠的转换。0 是合法时间；是否使用时间戳由入口区分。
- 同一 Link 的 RX indication（含普通入口）必须保持时间顺序，时间逆序和未来时间戳返回 TP_STATUS_INVALID_TIMESTAMP；无效事件不会进入 FIFO。确认允许不同顺序到达，仍要求原 frame、token、入口时间匹配。先收到 FC/CF、后收到较早的真实发送确认是支持场景。
- FIFO 仍按软件事件入队顺序处理。目标 Link 的带时间戳事件按事件时间检查截止期限；其它 Link 仍按到达时间检查。本机必须及时交付 DL 事件并进行调度。带时间戳不能撤销已经执行的超时、取消、错误回调或补救丢失的帧。如果一个真实及时的硬件事件在软件已处理超时之后才交付，它不会使旧事务复活；目标通道被其他事件提前超时的情形亦然。不要把延迟到达的历史事件时间戳当作实时处理保证。
- 实际确认时间戳能改进 N_Bs、N_Cs、N_Cr、STmin 等时序参考和统计精度，但硬件必须提供可信的确认及时间戳。PCAN Write 成功不必然等于物理总线 ACK。

### 3.4 调度与路由

正常优先级 FC > Functional SF > Physical Data。每一次 DL 受理后重新评估两类突发计数，达到 quota 时优先尝试对应低优先级 lane，支持 DL 有多个现实发送缓冲的情形。各类独立 round-robin；每次调度每类最多遍历一次，额外紧急 FC 扫描亦有界。已临近 FC 期限（retry_interval_us 内）的请求可绕过 quota；除紧急 FC 例外之外，只有存在可受理的下级请求才能兑现降级机会。BUSY 不增加 quota；DL 已接受帧不能撤回。持续紧急流量、总线拥塞、操作系统或业务回调阻塞时，不保证硬实时最大延迟。

等待发送受理、缓冲 ready、STmin 的 next-deadline 提示包含真正的截止时刻（恰好 deadline 仍可以尝试）。如果恰好到截止时刻仍 BUSY，则下次唤醒为 deadline+1 us 进行超时判断；等待已受理帧确认则使用 deadline+1 us。调度器所有请求均进行真实提交截止检查。

CAN ID/IDE/FD 建成排序路由索引，Manager DL 路由由线性扫描改为二分查找 O(log N)。空槽不参与调度。注册/销毁为非并发生命周期操作。下次唤醒扫描在 owner 持有所有权但未持生产者锁时执行，最终重新加锁检查 FIFO 后发布结果，减少临界区扫描时间。TP 仍保留 FIFO，不额外依赖 FIFOQUEUE。

### 3.5 诊断及代码规范

can_iso_tp_manager_get_diagnostics()：owner idle 时复制当前统计，owner active 时复制最近已发布的一致快照。包含 FIFO 峰值、故障溢出、时钟回退、无效时间戳、故障清空事件、DL 事件入队拒绝、未匹配确认、部分非法 PDU 忽略、DL 受理/BUSY/ERROR/EXPIRED、TX/RX 最终结果及 error detail 分类计数。所有计数饱和不回绕。ignored_pdus 统计长度/填充等非法 PDU 及未知 PCI，不是总线其它 CAN ID 的过滤计数；tx_results/rx_results 对应向上层实际报告结果。

内部类型 tp_early_frame_t、状态 TP_TX_CF_WAIT_REQUEST、TP_TX_CF_WAIT_STMIN、TP_RX_WAIT_BUFFER_READY、fc_burst_count、高优先级计数等统一。mcu_lock.c/.h 移到 tp_lock/tp_lock.c/.h（同一职责，支持 Windows SRWLOCK、Linux pthread 和 MCU port）。ISO 标准服务名 N_USData_*、L_Data_* 保留；定时器配置字段改为 n_as_ms 等，协议名称及语义不变。V9.1 保留实现逻辑，将核心拆分为 8 个职责模块。

## 4. 参数表

| 参数 | 默认值 | 计时/作用 |
|---|---:|---|
| `timing.n_as_ms` | 1000 ms | 成功受理的物理帧 L_Data.req → L_Data.con |
| `timing.n_ar_ms` | 1000 ms | 成功受理的 FC L_Data.req → L_Data.con |
| `timing.n_bs_ms` | 1000 ms | FF/非最终块 CF 确认、有效 WAIT 重载 → FC |
| `timing.n_br_ms` | 100 ms | FF、块尾 CF、WAIT 确认 → 下一 FC 受理；本地准备预算 |
| `timing.n_cs_ms` | 200 ms | CTS 或前一 CF 确认 → 下一 CF 受理；含 STmin 的本地准备预算 |
| `timing.n_cr_ms` | 1000 ms | CTS 确认、合法 CF 到达 → 下一合法 CF |
| `timing.submit_timeout_ms` | 0 | 本地发送受理预算，0 继承 A 类配置 |
| `timing.functional_n_as_ms` | 0 | 功能 SF 独立确认超时，0 继承 N_As |
| `flow_control.n_wft_max` | 0 | 本地连续成功确认的 WAIT 数量，0 不发送 WAIT；对端 WAIT 不限制 |
| `flow_control.fc_wait_interval_ms` | 0 | 0 = 半 N_Br，否则严格小于 N_Br |
| `flow_control.fc_bs` | 0 | CTS 的本地 BS，0 无限 |
| `flow_control.stmin_code` | 0 | 本地 CTS 编码；发送端采用每个对端 CTS 的参数 |
| `flow_control.tx_dlc` | 8 | Classic 8，FD 8..15 对应 8..64 bytes |
| `padding.padding_byte` | 0 | TX 填充 |
| `padding.rx_padding_byte` | 0 | RX 期望填充，仅启用内容校验生效 |
| `padding.rx_padding_content` | IGNORE | CHECK 独立于长度策略检查填充内容 |
| `padding.rx_padding_mode` | ACCEPT_BOTH | 接受 8 字节/优化短帧；也可设严格模式 |
| `padding.rx_fc_mode` | STANDARD | 可显式允许 FD 扩展 FC 填充（设备互操作） |
| `padding.tx_padding_mode` | PAD_TO_8 | 可设 OPTIMIZE_LENGTH；FD >8 始终合法 DLC 舍入 |
| `address.channel_mode` | PHYSICAL_ONLY | FUNCTIONAL_ONLY 或 PHYSICAL_AND_FUNCTIONAL 必须显式启用 |
| `scheduler.retry_interval_us` | 1000 us | 本地重试唤醒提示及紧急 FC 阈值 |
| `scheduler.priority_burst_limit` | 0 | 内部默认 4；可指定 1..65535 |

STmin 0x00..0x7F 为 ms，0xF1..0xF9 为 100..900 us；收到 CTS 保留值则在当前分段传输剩余期间按 127 ms。N_Br/N_Cs 超限有专用 detail，API 结果 N_ERROR；RX 资源耗尽且 WAIT 配额阻止发送才返回 N_WFT_OVRN。FC.OVFLW 仅用于 FF 长度超过接收 buffer，发送成功不产生新的接收 indication；V8 增加独立本地溢出 detail。

## 5. DLL 接口及接入

### 5.1 Caller-owned opaque storage（只包含 can_iso_tp.h）

```c
struct tp_abi_info_t abi;
if (can_iso_tp_get_abi_info(&abi, sizeof(abi)) != TP_STATUS_OK ||
    abi.abi_version != TP_ABI_VERSION)
    return TP_STATUS_INVALID_PARAM;

//Caller allocates and zero-initializes correctly aligned storage.
//On PC malloc/calloc are normally sufficiently aligned for these objects;
//check abi.*_alignment, size and pointer_size before using them.
can_iso_tp_manager_t* manager = NULL;
can_iso_tp_link_t* link = NULL;
void* manager_storage = calloc(1, abi.manager_size);
void* link_storage = calloc(1, abi.link_size);
void* physical_storage = calloc(1, abi.physical_size);
//Check all allocations; initialize m, c, RX buffer and callbacks first.
can_iso_tp_manager_create_in_storage(manager_storage, abi.manager_size, &m, &manager);
can_iso_tp_manager_add_channel_in_storage(manager, 0, link_storage, abi.link_size,
    physical_storage, abi.physical_size, &c, &link);
//Check each return status; abort/drain/destroy then free storage.
```

功能-only 通道传 NULL physical_storage / 0 physical_size。所有对象首次使用必须清零，大小、对齐、归属、重叠会检查；调用者必须提供真实有效且生命周期足够长的内存，不能通过 API 校验未知地址的可访问性。直接 C 静态封装仍可使用 private.h 中真实类型和原 create/add_channel API。示例 tests/test_public_api.c 仅包含公开头文件，覆盖 opaque 对象创建、错误参数、独立动态库调用和多发送缓冲调度。TP 库本身不分配堆内存；示例由调用者分配。

### 5.2 DL 提交契约

```c
tp_dl_result_t TP_CALL dl_request(can_iso_tp_link_t* link,
    const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us)
{
    //Use the SAME monotonic clock as Manager.
    //At actual submission boundary, return TP_DL_EXPIRED if expired.
    //Copy msg before returning; preserve token and frame bytes.
    //Return TP_DL_OK only on accepted request, then exactly one confirmation.
    //TP_DL_BUSY: not accepted; no confirmation. TP_DL_ERROR: fatal refusal.
}
```

上段为伪代码，必须与实际 DL 驱动接口适配。TP_DL_OK 后 DL 必须保留 token 与准确帧数据并最终确认一次。不能将成功入队无条件解释成总线物理完成。TP 无法撤回已提交 CAN 帧，也无法使驱动缓存硬件实时优先级抢占。

### 5.3 调用及生命周期

- can_iso_tp_init_defaults(&c) 后显式设置物理/功能 ID、回调、RX buffer 和参数；Manager 配置 get_time_us/L_Data_request 为必填，时钟必须单调、快速、线程安全、不重入 TP。
- can_iso_tp_manager_N_USData_request(manager, channel_id, addressing_type, data, size) 成功仅表示请求受理，最终恰好一次 N_USData_confirm；同 lane 只有一个 outstanding request。TX data 在确认前须有效且不变。
- can_iso_tp_manager_process(manager) 根据事件和时间触发协议；100 us STmin 要求足够精细的调度。can_iso_tp_manager_get_next_deadline_us() 返回绝对 us，0=立即处理，UINT64_MAX=无待处理工作，TP_STATUS_BUSY=owner 正占有状态。应用应收到新事件时重新唤醒/计算更早期限。
- inline 模式 API 可能在获得 Event Owner 的调用线程同步执行回调；process-only 模式由指定调用 process 的线程执行协议回调；回调可排队提交新事件但必须快速返回，不得阻塞等待同一 Manager 后续事件。RX buffer 借用指针仅回调期间有效；失败 indication 的长度可能是部分重组数据。
- can_iso_tp_get_timing_stats() / can_iso_tp_manager_get_diagnostics() 在 owner active 和 idle 都可读取一致快照。
- abort_tx/abort_rx/abort_all 以 FIFO 事件取消事务。不能撤销已受理的 DL 报文。停止新请求、request_stop、等待 STOPPED、停止并 join 所有生产者、排空旧 DL 事件及应用回调（仅在 DL 已完全静默时可明确 dl_quiesced），销毁 can_iso_tp_manager_destroy()，再释放 caller-owned storage；不能让旧 token 确认进入重建的 Manager。
- 注册、销毁、修改配置是生命周期操作，禁止与正在运行的事件 API 并发。注册后不可直接修改 config。不同接收通道的 RX buffer 不可重叠，亦不可与 Manager / Link / Physical storage 重叠。

### 5.4 PC 原生 worker 接入顺序（示例）

```c
struct can_iso_tp_manager_init_t m = {0};
struct can_iso_tp_init_t c;
struct tp_pc_worker_t worker = {0};
can_iso_tp_init_defaults(&c);
c.address.physical_tx_id.id = 0x7e0;
c.address.physical_rx_id.id = 0x7e8;
c.timing.n_as_ms = 500;
c.timing.n_ar_ms = 500;
c.timing.n_bs_ms = 1000;
c.timing.n_br_ms = 100;
c.timing.n_cs_ms = 200;
c.timing.n_cr_ms = 1000;
c.flow_control.n_wft_max = 0;
c.flow_control.fc_bs = 0;
c.flow_control.stmin_code = 0;
c.flow_control.tx_dlc = 8;
m.scheduler.retry_interval_us = 1000;
m.scheduler.priority_burst_limit = 4;
//Set c.rx_buffer/capacity, upper callbacks, m.L_Data_request, user_context.
//tp_pc_worker_init(&worker, &m) sets clock, wake signal and process-only mode.
//Create manager, register all channels, then tp_pc_worker_start(&worker, manager).
//Route DL indications/confirmations through TP APIs, do not call process from producers.
//To shut down: stop new user requests; tp_pc_worker_stop_join(&worker, TP_STOP_DRAIN, 1000).
//Keep DL confirmations flowing during drain; then close DL and join all producers.
//If confirmations remain, call can_iso_tp_manager_dl_quiesced(manager) only after DL quiescence.
//can_iso_tp_manager_destroy(manager), then tp_pc_worker_destroy(&worker).
//Free caller-owned storage last. Check every return status.
```

worker 是示例静态适配器，须与 m、Manager、Link、DL 及 payload 生命周期配合。init 成功后 m.user_context 指向 worker，原应用 context 保存在 worker.app_context；各 Link 的 user_context 不变。worker_init 后如果创建 Manager/注册/开启线程失败，调用方仍负责释放成功初始化的资源；只有成功初始化的 worker 才可 destroy。若线程启动失败且 Manager 已创建为 process-only，调用 request_stop(manager, TP_STOP_IMMEDIATE, 0)/process 使其 STOPPED 后方可销毁。避免从 worker 本身调用 stop_join。

## 6. 编译与目录

在 TP 目录可独立执行以下命令。C++ 编译器仅供测试使用。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A Win32 -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

公共头文件为 `export/can_iso_tp.h`。正式 DLL 与导入库在 `export/x86/Release`，测试和示例在 build 中。私有头文件不对外传播。`ISO_TP_MAX_CHANNELS`、`ISO_TP_MAX_EVENTS` 和 `ISO_TP_MAX_PENDING_DL` 是构建选项。单独构建 TP 时可开启 `ISO_TP_CLASSIC_ONLY`，多层工程要保持默认的 76 字节帧 ABI。

在 Linux 上可用 `bash tests/run_gcc_tests.sh` 验证两种帧配置。`examples/tp_pc_worker.c` 和对应头文件仅供独立示例与线程测试使用。应用已由 UDS 调度 TP，无需另起 TP 线程。旧测试记录为历史基准，本次验证见整合工程根目录。
