# CAN ISO-TP V9.1.0 工程架构与 DLL 接口

基线：ISO_TP_Optimized_V9.zip。版本 V9.1.0，ABI 10（Win32 从 Cdecl 改为 StdCall，公共函数与回调均改变调用约定）。ISO-TP 协议、状态机、参数、计时规则、调度和停机逻辑均沿用 V9。仅调整模块边界、内部函数链接属性/命名、注释及 DLL 调用约定。功能寻址仍只有 SF TX；Extended/Mixed Addressing、功能寻址 RX 仍不属于本工程范围。

## 1. 分层和接口

![应用、TP、DL 接口架构](TP_Interface_Architecture.png)

- **Application / UDS Client**：PowerShell 脚本或独立 UDS DLL，负责 UDS 服务、P2/P2*、NRC 0x78、S3 及 TesterPresent 调度。
- **ISO-TP DLL**：只处理 N-SDU 分段传输、重组、流控、时间参数和独立通道。公共接口只有 `can_iso_tp.h`。
- **DL Adapter / CAN DLL**：负责设备、位率、CAN 收发以及物理发送确认。DL adapter 将驱动原生 CAN 结构转换为 `struct tp_can_frame_t`，将实际确认与 TP 原 frame、token 关联。
- **CAN 总线 / ECU**：无需知道上位机内部线程、队列或 DLL 架构。
- 库不提供 UDS 实现、不直接链接 PCAN DLL、不内置 TesterPresent。

## 2. 核心模块

![核心模块与事件流](TP_Core_Architecture.png)

| 文件 | 主要职责 | 主要模块间入口（内部链接，不导出） |
|---|---|---|
| `can_iso_tp.c` | 公共 API、参数校验、Manager/Link 注册、路由索引与生命周期 | 调用 tp_manager_enqueue_event、tp_manager_process_events |
| `tp_manager.c` | FIFO、事件 Owner、独立通道事件分发、超时调度、优先级与公平调度、快照、故障恢复 | tp_manager_enqueue_event / tp_manager_process_events |
| `tp_tx.c` | 物理发送状态机、FC 处理、独立功能 SF 发送 | tp_tx_start_request / tp_tx_on_flow_control / tp_tx_on_data_confirm / tp_functional_tx_start_request / tp_functional_tx_on_confirm |
| `tp_rx.c` | 物理接收状态机、重组、本地 FC、WAIT 与 buffer readiness | tp_rx_on_frame / tp_rx_on_fc_confirm / tp_rx_process_timer / tp_rx_try_request_fc |
| `tp_frame.c` | CAN DLC、PCI、数据长度、padding、SF/FF/CF 编解码 | tp_tx_pack_single_frame / tp_tx_pack_first_frame / tp_tx_pack_consecutive_frame / tp_rx_decode_single_frame / tp_rx_decode_first_frame / tp_rx_validate_cf_length |
| `tp_dl.c` | 驱动提交、最终 deadline、Token 及确认义务跟踪 | tp_dl_request_frame / tp_pending_dl_confirm_locked / tp_pending_dl_cancel |
| `tp_time.c` | 单调时钟、STmin 转换、时间及诊断统计 | tp_get_time_us / tp_get_time_us_locked / tp_stmin_to_us / tp_record_timer_sample |
| `tp_abi.c` | 公开结构布局、对象存储大小、容量与 ABI 查询 | 公开 API get_abi_info / get_abi_layout |
| `can_iso_tp_private.h` | 内部 Manager、Link、Physical、状态及事件存储 | 无公开导出 |
| `can_iso_tp_internal.h` | 共享内联操作、模块间私有原型、锁约束 | 无公开导出 |
| `tp_exports.inc` | Win32 未修饰导出别名的函数名与栈字节数 | 构建元数据，无代码逻辑 |
| `tp_lock/tp_lock.c/.h` | Windows SRWLOCK、POSIX mutex 或 MCU port | tp_lock_init / tp_lock_enter / tp_lock_exit / tp_lock_destroy；不导出 |
| `examples/tp_pc_worker.c/.h` | 上位机原生工作线程、时钟、唤醒例程 | 独立示例，不属于 TP DLL 核心 |

从外部只包含 `can_iso_tp.h`。不要包含 private/internal 头文件；源码级原生集成例程和白盒测试需要内部对象布局时才使用 private。

每条总线拥有一个 Manager；同一 Manager 的多条 Link 可独立传输，各有独立物理 TX、物理 RX 与功能 TX lane。FIFO 和实际 CAN 提交由 Manager 统一调度。同一 lane 的 N-SDU 请求不能重叠。状态机只由事件 Owner 执行；生产者只负责准入、提交事件/唤醒和等待上层回调。在 process-only 模式下，只有指定工作线程运行 `manager_process()`；INLINE 模式则允许第一个空闲生产者成为 owner。

## 3. 全部公开函数（32 个）

表中所有名字均带 `can_iso_tp_` 前缀；准确声明与参数类型见 `can_iso_tp.h`。

| 类别 | 函数名（省略 can_iso_tp_ 前缀） | 使用目的 |
|---|---|---|
| ABI | get_abi_info | 版本、指针大小、对象大小/对齐、容量 |
| ABI | get_abi_layout | 结构体成员大小、偏移与对齐 |
| 配置 | init_defaults | 用默认配置初始化 |
| 配置 | check_timing_budget | 可选对端时间预算检查 |
| 创建 | manager_create_in_storage | 用调用者分配的 opaque storage 创建 Manager |
| 注册 | manager_add_channel_in_storage | 用 opaque storage 注册 Link/Physical |
| 创建 | manager_create | 原生源码集成创建 Manager；需 private 布局 |
| 注册 | manager_add_channel | 原生源码集成注册 Channel；需 private 布局 |
| UDS → TP | manager_N_USData_request | 按 Manager 和 Channel ID 请求发送 |
| UDS → TP | N_USData_request | 按 Link handle 请求发送 |
| 取消 | abort_tx | 取消指定 TX lane |
| 取消 | abort_rx | 取消物理 RX |
| 取消 | manager_abort_all | 取消当前 Manager 下所有事务 |
| DL → TP | manager_L_Data_indication | 按 CAN 地址路由 RX frame |
| DL → TP | manager_L_Data_indication_at | RX frame + 实际时间戳 |
| DL → TP | manager_L_Data_confirm | 原 frame + error + token 确认 |
| DL → TP | manager_L_Data_confirm_at | 确认 + 实际时间戳 |
| DL → TP | L_Data_indication | 按 Link 送入 RX frame |
| DL → TP | L_Data_indication_at | Link RX + 时间戳 |
| DL → TP | L_Data_confirm | 按 Link 反馈发送确认 |
| DL → TP | L_Data_confirm_at | Link 确认 + 时间戳 |
| 工作线程 | manager_process | 推进状态机 / 定时调度 |
| 工作线程 | manager_get_next_deadline_us | 查询下一处理时间 |
| 统计 | get_timing_stats | 指定 Link 时间统计 |
| 统计 | manager_get_diagnostics | Manager 全局诊断快照 |
| 生命周期 | manager_get_state | 查询运行/停机状态 |
| 查询 | get_channel_id | 查询 Link 的注册 ID |
| 查询 | get_user_context | 查询 Link 的用户 context |
| 查询 | manager_get_user_context | 查询 Manager 用户 context |
| 停机 | manager_request_stop | IMMEDIATE 或 DRAIN |
| 停机 | manager_dl_quiesced | 当 DL 已完全停止时释放未归还义务 |
| 停机 | manager_destroy | 安全销毁 Manager |

### 3.1 回调函数指针（9 个，均 TP_CALL）

这些不是 TP DLL 主动导出的全局函数或变量，而是由调用方提供的函数地址，注册在配置结构中。所有状态和配置均按 Manager/Link 实例管理。

| 配置对象 | 成员 | 公共类型 |
|---|---|---|
| tp_callback_config_t | N_USData_indication | tp_n_usdata_indication_fn |
| tp_callback_config_t | N_USData_confirm | tp_n_usdata_confirm_fn |
| tp_callback_config_t | N_USData_FF_indication | tp_n_usdata_ff_indication_fn |
| tp_callback_config_t | print_debug | tp_print_debug_fn |
| tp_callback_config_t | rx_ready | tp_rx_ready_fn |
| tp_callback_config_t | report_error | tp_report_error_fn |
| can_iso_tp_manager_init_t | get_time_us | tp_get_time_us_fn |
| can_iso_tp_manager_init_t | L_Data_request | tp_l_data_request_fn |
| can_iso_tp_manager_init_t | wake_worker | tp_wake_worker_fn |

配置示例：

```c
#include "can_iso_tp.h"

//This adapter is implemented in the application's own native module.
extern tp_dl_result_t TP_CALL my_dl_request(can_iso_tp_link_t* link,
    const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us);
extern uint64_t TP_CALL my_clock(void* context);
extern void TP_CALL my_tx_confirm(can_iso_tp_link_t* link,
    tp_addressing_type_t type, const uint8_t* payload, uint32_t size, tp_result_t result);
extern void TP_CALL my_rx_indication(can_iso_tp_link_t* link,
    const uint8_t* payload, uint32_t size, tp_result_t result);

void init_tp_configs(struct can_iso_tp_manager_init_t* manager_cfg,
    struct can_iso_tp_init_t* link_cfg)
{
    *manager_cfg = (struct can_iso_tp_manager_init_t){0};
    manager_cfg->get_time_us = my_clock;
    manager_cfg->L_Data_request = my_dl_request;
    can_iso_tp_init_defaults(link_cfg);
    link_cfg->callbacks.N_USData_confirm = my_tx_confirm;
    link_cfg->callbacks.N_USData_indication = my_rx_indication;
    //Assign CAN IDs, rx_buffer, capacities and user contexts; create/register storage.
}
```

**DL adapter 不能将用户的 `Data_Link.h` 中的 `CAN_msg` 直接强制转换为 `tp_can_frame_t`。** 两个结构布局以及确认签名不同；使用显式转换，保存 token，只有实际 DL 接收成功/发送完成事件才能反馈给 TP。旧 PCAN DL 如果仅表示已提交给驱动，需要先明确实际确认语义。

## 4. DLL import/export 及 StdCall

所有公开函数的数据类型、回调类型与静态配置常量均在 `can_iso_tp.h`，声明在 `TP_API ... TP_CALL ...` 区域。

| 场景 | 预处理器宏 | TP_API (Windows) | TP_CALL (Windows) |
|---|---|---|---|
| 编译 DLL 本身 | ISO_TP_BUILD_DLL（自动启用 ISO_TP_SHARED） | __declspec(dllexport) | __stdcall |
| 外部工程链接 DLL | ISO_TP_SHARED，不定义 ISO_TP_BUILD_DLL | __declspec(dllimport) | __stdcall |
| 静态库 / 直接编译源码 | 两个宏都不定义 | 空 | __stdcall |

非 Windows 使用平台原生 C 调用约定。Win64 使用系统统一的 x64 ABI；Win32 的函数与 callback 均是 StdCall。API 通过 `extern "C"` 可由 C++ 引用。MSVC Win32 额外导出无修饰函数名作为同一实现的 alias，保留原修饰符号供 import library 使用；MinGW 32 位 CMake 配置提供等价 alias 链接选项。由于参数与调用栈约定变更，本版 ABI 标识为 10，不能混用 V9 的 Cdecl 函数指针。

不导出可修改的全局变量。通过公开结构、opaque handle、配置回调和 getter 获取状态；所有外部读写都走 API。这样避免多 Manager 争用同一个全局回调或全局状态。

PowerShell/C# P/Invoke 约定示例（只展示调用约定与一个简单 API）：

```csharp
[DllImport("can_iso_tp_core.dll", EntryPoint = "can_iso_tp_manager_process",
    ExactSpelling = true, CallingConvention = CallingConvention.StdCall)]
public static extern int ManagerProcess(IntPtr manager);

[UnmanagedFunctionPointer(CallingConvention.StdCall)]
public delegate ulong TpClock(IntPtr userContext);
```

其他接口按实际 `can_iso_tp.h` 签名封装；先用 get_abi_info/get_abi_layout 核对 ABI=10、进程位宽和结构体布局。回调 Delegate 必须保持强引用直到生产者已停止、TP 已停机；不要让工作线程跨 PowerShell runspace 执行脚本回调，实际应用推荐用原生 adapter 或线程安全队列转交结果。

## 5. 请求、确认和关闭的顺序

1. 使用 get_abi_info/get_abi_layout 检查 ABI 与存储规格、设置 default config。
2. 分配 Manager/Link/Physical 的零初始化、自然对齐存储；创建并注册全部通道（禁止并发注册）。
3. 连接平台 clock、DL request 和上层回调；启动 native worker 或应用轮询。
4. UDS 调用 N_USData_request；TP_STATUS_OK 只是接受请求。直到 N_USData_confirm，TX payload 必须有效且不变。
5. Owner 按配置计时并调度 CAN frame。只有 TP_DL_OK 才建立实际发送确认义务，驱动 adapter 需要报告帧与原 token。
6. DL 提交收到的帧给 L_Data_indication，提交实际发送成功或失败给 L_Data_confirm；使用 _at 需与 TP 同一个单调时钟 epoch。
7. RX 回调中数据为暂借指针，要跨回调使用必须先复制。
8. 停止新业务，request_stop(mode, timeout_ms)，继续驱动 process 直至 STOPPED。DRAIN 期间仍接收 DL confirm。
9. 停止、关闭并 join 所有 DL/API 生产者；若仍有未归还确认，只有完全静默可调用 dl_quiesced。
10. destroy 成功以后才能释放 opaque storage、RX buffer、callback 所有者及卸载 DLL。

## 6. 构建

```powershell
cmake -S . -B build-win32 -G "Visual Studio 17 2022" -A Win32 -DTP_BUILD_SHARED=ON
cmake --build build-win32 --config Release
ctest --test-dir build-win32 -C Release --output-on-failure
dumpbin /exports build-win32\Release\can_iso_tp_core.dll
```

CMake 仍支持静态库、Classic-only 和独立 tests/examples；原有核心 target 名仍为 can_iso_tp_core。采用手动 VS 工程时需包含八个核心 C 文件与 tp_lock.c，不要仅编译 can_iso_tp.c。CMake 已自动设置导入/导出宏。

Graphviz 源文件 `TP_Interface_Architecture.dot`、`TP_Core_Architecture.dot` 可编辑，SVG 为矢量图，PNG 适合直接查看。
