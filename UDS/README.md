# UDS Client V1.0 使用说明书

适用于 PC 端诊断与刷写上位机 · UDS ABI 1 · ISO-TP V9.1 / ABI 10 · 通用 DL ABI 2

宿主代码位于同级 `Application` 文件夹。三个 DLL 按函数指针连接。每条物理总线各有一套 TP Manager、UDS Manager 和适配器。原生线程负责超时、传输和事件唤醒。应用只传完整的 UDS PDU。

## 1. 先在无硬件环境验证工程

以解压后的 `UDS` 为工作目录。根目录 `CMakeLists.txt` 要求 CMake 3.21 或以上。以下按 VS 2022、Win32 构建，下面显式打开测试和示例。

```powershell
cmake -S . -B build-x86 -G "Visual Studio 17 2022" -A Win32 -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON
cmake --build build-x86 --config Release
ctest --test-dir build-x86 -C Release --output-on-failure
.\build-x86\examples\Release\uds_example.exe
```

`examples/main.c` 通过本地回调演示同步 API，不加载 TP、DL，也不向车辆发送请求。运行结果如下。

```text
10 03  -> 50 03 00 32 01 F4
14 FF FF FF  -> 54
```

构建产物在 `export\x86\Release`。只编译 DLL 可在配置时附加 `-DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF`。若要编译 x64，请另用 `build-x64` 和 `-A x64`。不同架构使用不同的构建目录。

### 工程分工

| 文件 | 内容 |
|---|---|
| `export/uds.h` | 通用 UDS API、回调类型、结构体和状态码 |
| `uds/uds.c`、`uds/uds_internal.h` | 事务状态机、定时器、客户端和功能保活组 |
| `uds/uds_session.c` | 会话跟踪、服务端时间换算、P3 保护间隔 |
| `uds/uds_pc.c`、`uds/uds_pc.h` | 工作线程、锁、唤醒和单调时钟 |
| `uds/uds_abi.c`、`port/uds_exports.c` | ABI 查询、错误文本与 MSVC Win32 导出别名 |
| `export/uds_tp_adapter.h`、`port/uds_tp_adapter.c` | 将 UDS 端点映射到 TP 逻辑通道，转发收发回调 |
| `TP_INCLUDE_DIR` | 由宿主工程提供的 TP 公开头文件目录 |
| `../Application/DiagnosticHost.cs` | 动态加载、校验 ABI、连接函数指针、申请和释放资源 |

## 2. 在 32 位 PowerShell 中运行

在整合工程根目录按 `Application/README.md` 操作。默认只检查配置。枚举和实际通信使用 32 位 Windows PowerShell 与 x86 DLL。以下两条命令均为离线检查。

```powershell
.\Application\UdsClient.ps1 -Mode Validate
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu TBOX
```

## 3. 从宿主添加请求

在流程内使用 `Invoke-UdsBatch`。例如，读取 VIN 的完整请求为 `[byte[]](0x22,0xF1,0x90)`，回显长度为 2。在 C# 中可以使用 `EcuClient.ExecuteRequest`，也可以先对各客户端调用 `SubmitRequest`，再逐个调用 `WaitForResult`。同一客户端一次只接受一笔事务。

## 4. 从 C/C++ 调用

包含 `uds.h`。以下片段假定 `client` 已按第 7 节创建并已启动原生工作线程。数据长度单位为字节。

```c
struct uds_request_options_t opt = {0};
struct uds_result_t result = {0};
const uint8_t request[] = {0x22, 0xF1, 0x90};
uint8_t response[4096];

opt.echo_len = 2;
opt.timeout_ms = 5000;
uds_status_t rc = uds_client_request(client, request, sizeof(request),
                                     &opt, response, sizeof(response), &result);
if (rc == UDS_OK) {
    /* Check result.response_len before reading application data. */
} else if (rc == UDS_NEGATIVE_RESPONSE) {
    /* Read result.nrc and the original 7F 22 xx response. */
} else if (rc == UDS_E_BUFFER && result.status != UDS_E_BUFFER) {
    /* Allocate result.response_len bytes and retry uds_client_get_result. */
}
```

请求长度必须大于 0 且不超过 `max_request_size`。当前实现拒绝 `0x7F` 及大于 `0xBF` 的请求 SID。`10`、`11`、`3E` 至少需要两个字节。`options` 可为 `NULL`，等价于全零。`echo_len` 必须小于请求长度。

### 匹配和抑制肯定响应

- 正响应先匹配请求 SID 加 `0x40`，然后比较指定的回显字节。`10` 和 `11` 还会核对子功能。`UDS_REQUEST_MASK_SUBFUNCTION` 仅忽略第一个回显字节的 bit 7。
- 若服务支持抑制肯定响应，调用者要在报文中设置相应位，并在 `flags` 指定 `UDS_REQUEST_SUPPRESS_POSITIVE`。DLL 不自动改写请求。手动发送 `3E 80` 并设置 `echo_len=1` 时，可组合上述两个标志。自动功能保活模式下禁止额外手动发送 `3E`。

### 手动功能请求与刷写保活

`UDS_REQUEST_FUNCTIONAL = 4u` 指定功能 TX 路由，可以和抑制肯定响应、子功能掩码标志分别组合。只扩展原有 flags 位，结构布局、stdcall 导出及 ABI 版本保持不变，使用该功能须重新编译 UDS.dll。旧库会拒绝未知标志。

- 配置非零 `functional_endpoint`，用 `TP_FUNCTIONAL` 绑定功能单帧链路。手动功能请求和自动 3E 80 共享发送通道，发送确认由端点和 token 共同识别。
- 选择一个客户端提交。响应按该客户端的物理 RX 路由收集，不汇总其他 ECU 的应答。同组并发手动广播返回 BUSY。没有功能端点时拒绝请求。
- 抑制请求在发送确认后等待所选 P3。有效间隔继承现有策略，取 P3Phys 或 P3Func 与初始 P2 或 P6 的较大值。最终否定响应仍上报，匹配的 78 转入增强等待。
- 静默结束返回 UDS_NO_POSITIVE_RESPONSE。BcmFlash 使用 uds_client_set_session 记录本地会话提示，复位前暂停保活。已确认的 50 和 51 仍由 UDS 状态机管理。
- 工作流层的 F002 例外只适用于指定例程，不改变 UDS 层对 NRC 的判定。参见 [应用层说明](../Application/BcmFlash.md)。

- 匹配的负响应应为 `7F 请求SID NRC`。`7F 22 78` 使正在进行的 `22` 转入增强等待，DLL 不重发请求。再次收到匹配的 `78` 会重装增强计时器。即使原请求抑制肯定响应，收到 `78` 后也要等最终响应。其他 SID 的 `78` 不延长本笔等待。

### 异步方式

按 `uds_client_request_async → uds_client_wait → uds_client_get_result` 使用。提交成功时 DLL 已复制请求，可复用调用方输入缓冲区。需要并发访问两个 ECU 时，先分别提交两个 Client，再等待各自完成。

| 调用 | 返回值的实际含义 |
|---|---|
| `uds_client_request_async` 返回 `UDS_OK` | 已受理，可选输出本地事务 ID |
| `uds_client_wait(client, 50)` 返回 `UDS_E_WAIT_TIMEOUT` | 调用方已经等了 50 ms，事务仍可能在执行。继续等或显式取消 |
| `uds_client_wait` 返回 `UDS_OK` | 结果可取，最终结果仍需用 `get_result` 判断 |
| `uds_client_get_result` 返回 `UDS_PENDING` | 当前没有可提取的结果。未提交或已消费也可能得到该值 |
| `uds_client_get_result` 交付最终结果 | 通常消费一次。调用方缓冲区过小的例外见第 9 节 |

`wait_ms=0` 为立即检查，`UINT32_MAX` 为无限等待调用方通知。同步请求内部使用无限等待，但仍受已配置的协议和总时限约束。一个 Client 由一个业务所有者协调提交与取结果。即使 `active=0`，若 `result_ready=1`，也应先取走旧结果。

## 5. 设置 UDS 参数

### 先设默认值，再覆盖目标 ECU 的参数

`uds_manager_init_defaults` 和 `uds_client_init_defaults` 会清零结构体并写入默认值，必须在填自定义字段之前调用。使用现有脚本时，只需改 `Application/config/ecus.json` 里的 `Uds`。在 C 中，下列配置假定已将端点 1、2 分别绑定到物理和功能 Link。

```c
struct uds_client_config_t cfg;
uds_client_t *client = NULL;

uds_client_init_defaults(&cfg);
cfg.physical_endpoint = 1;
cfg.functional_endpoint = 2;
cfg.keep_alive_mode = UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT;
cfg.timing.timing_mode = UDS_TIMING_FROM_SERVER;
cfg.timing.response_mode = UDS_RESPONSE_START;
cfg.timing.s3_client_ms = 200;
cfg.timing.s3_server_ms = 5000;
cfg.max_request_size = 1048576;
cfg.max_response_size = 1048576;
uds_status_t rc = uds_client_create(manager, &cfg, &client);
```

检查 `rc == UDS_OK` 后才能使用 `client`。配置会复制到 Client，创建后再改 `cfg` 不生效。运行时先用 `uds_client_get_timing` 读出当前值，改目标字段，再在空闲时用 `uds_client_set_timing` 写回整个结构体。这样可以保留已经从 ECU 学到的参数。

### `uds_timing_t` 全部 17 个字段

时间单位为毫秒。下表把 DLL 默认值与 Application/config/ecus.json 中的主配置值分开。数值是工程配置，实际应按照目标 ECU 的诊断规范和链路延迟调整。

| C 字段 | JSON `Uds` 字段 | DLL 默认 | 主配置初值 | 用途 |
|---|---|---:|---:|---|
| `p2_client_ms` | `P2` | 100 | 1000 | 首次等待响应开始 |
| `p2_star_client_ms` | `P2Star` | 5100 | 5100 | 匹配 `78` 后等待下一个响应开始 |
| `p6_client_ms` | `P6` | 1000 | 1000 | 首次等待完整响应 |
| `p6_star_client_ms` | `P6Star` | 6000 | 6000 | 匹配 `78` 后等待完整响应 |
| `p3_client_phys_ms` | `P3Phys` | 100 | 100 | 抑制肯定响应后的物理保护间隔 |
| `p3_client_func_ms` | `P3Func` | 100 | 100 | 功能请求与共享保活组的保护间隔参数 |
| `s3_client_ms` | `S3Client` | 2000 | 2000 | 自动 TesterPresent 调度周期 |
| `s3_server_ms` | `S3Server` | 0 | **5000** | 已知 ECU 超时，0 表示未知，仅参与配置检查 |
| `delta_p2_ms` | `DeltaP2` | 50 | 50 | 在 P2ServerMax 上增加的 P2 余量 |
| `delta_p2_star_ms` | `DeltaP2Star` | 100 | 100 | 在 P2*ServerMax 上增加的 P2* 余量 |
| `delta_p6_ms` | `DeltaP6` | 950 | 950 | 在 P2ServerMax 上增加的 P6 余量 |
| `delta_p6_star_ms` | `DeltaP6Star` | 1000 | 1000 | 在 P2*ServerMax 上增加的 P6* 余量 |
| `tx_timeout_ms` | `TxTimeout` | 10000 | 10000 | 从事务受理到发送确认，包括排队和下层忙重试 |
| `request_timeout_ms` | `RequestTimeout` | 60000 | 60000 | 整笔事务总时限，0 关闭总时限 |
| `max_pending_count` | `MaxPending` | 0 | 0 | 允许的 `78` 次数，0 不限次数。设为 3 时第 4 次报错 |
| `timing_mode` | `TimingMode` | 0 | **1** | 0 手动，1 从会话响应更新 |
| `response_mode` | `ResponseMode` | 0 | 0 | 0 以响应开始为准，1 以完整响应为准 |

两组 P2、P6，两个 P3，S3Client、TxTimeout 都必须大于 0，即使某个模式暂不使用它们。S3Server 非零时，S3Client 必须小于 S3Server。Manager 的 `retry_interval_ms` 默认 1，必须非零，用于下层未受理的忙重试。

### 从报文计算当前时间参数

以 `10 03 → 50 03 00 32 01 F4` 为例。`00 32` 按大端解码为 50 ms。`01 F4` 是 500 个 10 ms，即 5000 ms。在脚本的自动模式下，后续请求得到以下预算。

| 运行时值 | 计算 |
|---|---|
| P2Client | 50 + 50 = 100 ms |
| P2*Client | 5000 + 100 = 5100 ms |
| P6Client | 50 + 950 = 1000 ms |
| P6*Client | 5000 + 1000 = 6000 ms |

`UDS_TIMING_FROM_SERVER` 要求匹配的 `50` 响应长度为 6，两个服务端时间均非零时才更新四项预算。`UDS_TIMING_MANUAL` 接受长度为 2 或 6 的匹配响应，保留手工设置。用 `uds_client_get_status` 查看服务端报告值，`uds_client_get_timing` 查看当前实际生效值。

### 一笔请求的计时顺序

1. **受理时**启动发送时限与总时限。`options.timeout_ms` 非零时替代 Client 总时限。大块传输要给排队、流控和分帧留足时间。
2. **正常收到整笔请求发送成功确认时**开始 P2 或 P6。`UDS_RESPONSE_START` 使用 P2/P2*，多帧响应收到有效首帧通知后，等待 TP 完成重组。若完成后发现 SID 或回显不符，恢复此前的原始截止时间。`UDS_RESPONSE_COMPLETE` 使用 P6/P6*，首帧不暂停此计时。
3. **匹配到 `78` 时**按当前模式重新等待 P2* 或 P6*。例如 `MaxPending=0` 仍会受到脚本 60 秒总时限限制。调整长耗时服务时，可只修改该笔请求传给 Begin 的 timeout 参数。
4. **到达截止时刻**即按过期处理。计时取回调到达软件的时间，调度延迟和调试暂停会影响观察结果。适配器会处理确认回调晚于响应的情况，提前收到正响应时要等发送确认成功才提交会话变化。

## 6. 保活调度与多 ECU 并发

### 选择 `KeepAliveMode`

| 模式 | 行为 | 使用条件 |
|---|---|---|
| `0` / `UDS_KEEP_ALIVE_DISABLED` | 关闭自动保活 | DLL 默认值 |
| `1` / `UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL` | 空闲时通过本 ECU 的物理 Link 发送 `3E 80` | 不插入正在执行的物理事务。保活占用期间应用提交可能返回 `UDS_E_BUSY` |
| `2` / `UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT` | 通过共享功能 Link 并行发送 `3E 80` | 创建时绑定非零功能端点，目标 ECU 支持该寻址策略。多物理总线示例默认关闭保活 |

自动保活要求本地会话值大于 1 且没有失步。成功进入扩展会话后开始安排下一次发送。默认会话 `01`、未知会话 `00` 和失步状态均不参与。匹配的复位肯定响应 `51` 会令会话记录失效。`uds_client_set_session` 只设置本地记录，不向 ECU 发送 `10`，也不能证明 ECU 仍处于该会话。

**为什么设了 200 ms 却可能更慢？** 有效 P3 保护间隔取对应 P3 配置和当前初始 P2 或 P6 的较大值。共享组按最早到期成员调度，一次发送确认后更新成员时间，并遵守组内最大的保护间隔。若改用完整响应模式且 P6 为 1000 ms，即使 `S3Client=200`，连续功能保活也会受 1000 ms 保护间隔限制。还要考虑未注册但能接收广播的 ECU、下层忙及操作系统调度。

### 同一物理通道访问两个 ECU

下表展示可选的扩展接法。端点号是应用分配的本地路由标识，可自行选择，与 CAN ID、设备句柄和枚举序号分别管理。

| 路由 | 本地端点 | TP Link | 示例 CAN ID | 使用者 |
|---|---:|---|---|---|
| ECU A | 1 | 物理 A | `7C1 → 7C2` | Client A |
| ECU B | 3 | 物理 B | `7C3 → 7C4` | Client B |
| 功能保活 | 2 | 功能 F | `7DF` | A、B 共享 |


四个 ECU 的实际绑定见 `Application/config/ecus.json`。共享功能端点只在同一个物理总线内生效。普通配置默认关闭保活，刷写快照启用并发功能保活。
每个 UDS Manager 最多 64 个 Client 和 32 个功能组。适配器全局路由表有 256 个槽，同一模块内的适配器共享。实际容量还受 TP、DL 和进程可用内存限制。创建时每个 Client 预分配独立的请求、响应缓冲区，默认各 65536 字节。当前脚本每个 Client 这两块合计 128 KiB，还需另计 TP 与托管数组。

## 7. 连接函数指针与初始化顺序

现有 PowerShell 工程由 `Add-Type` 编译 `../Application/DiagnosticHost.cs`，再由 `PhysicalChannel.Open()` 连接各 DLL 的原生函数地址。用户无需把 PowerShell 脚本块注册为收发回调。独立编写 C 宿主时可按同样的顺序初始化，另一份可运行参考是 `tests/test_tp_integration.c`。

```mermaid
flowchart TD
    PS["PowerShell 业务流程"] --> H["DiagnosticHost / EcuClient"]
    H --> C["UDS Manager 和各 ECU Client"]
    C -->|"完整请求 PDU"| A["UDS 内的 TP 适配器"]
    A -->|"端点映射"| P["TP 物理 Link"]
    A -->|"功能保活"| F["TP 功能 Link"]
    P --> T["同一 TP Manager"]
    F --> T
    T -->|"L_Data_request"| D["DL 物理通道"]
    D -->|"帧接收和发送确认"| T
    T -->|"N_USData 回调"| A
    A -->|"T_Data 回调"| C
```

### 7.1 加载 DLL 和校验 ABI

1. 加载 UDS、TP、DL 库。Windows x86 使用 `__stdcall`，导出函数和回调的调用约定都要匹配。直接链接 UDS 导入库的消费工程使用 `UDS_SHARED`，构建 DLL 用的 `UDS_BUILD_DLL` 由本工程设置。
2. 读取 `uds_get_abi_info`、`can_iso_tp_get_abi_info` 和 `DL_GetAbiInfo`。配套示例检查 UDS ABI 1、TP 9.1 ABI 10、DL ABI 2，TP 与 DL 的帧结构大小均为 76 字节。用 `uds_get_abi_layout` 校验宿主字段的偏移、宽度和对齐。保留本机指针宽度及自然对齐，不要强制 Pack=1。
3. 枚举并打开实际 DL 通道。调用 `DL_InitDefaults` 后再设置速率和确认方式，执行 `DL_InitChannel`。此处先不启动接收。
4. 从 TP DLL 解析下表全部六个入口，填入 `struct uds_tp_api_t`。UDS 适配器复制地址表，DLL 必须保持加载。

| `uds_tp_api_t` 字段 | ISO_TP.dll 导出符号 |
|---|---|
| `get_abi_info` | `can_iso_tp_get_abi_info` |
| `request` | `can_iso_tp_N_USData_request` |
| `abort_tx` | `can_iso_tp_abort_tx` |
| `abort_rx` | `can_iso_tp_abort_rx` |
| `process` | `can_iso_tp_manager_process` |
| `next_deadline` | `can_iso_tp_manager_get_next_deadline_us` |

### 7.2 创建管理器和逻辑通道

以下操作按顺序执行，每一个有状态返回值的调用都要检查是否成功。初始化失败时只释放已建立的资源。

1. 调用 `uds_tp_adapter_create(&api, &adapter)`，然后 `uds_manager_init_defaults(&mc)`，再用 `uds_tp_adapter_get_transport(adapter, &mc.transport)` 一次填好通用传输表。
2. 设置 `mc.get_time_us` 并调用 `uds_manager_create(&mc, &manager)`。配置 TP Manager 的时钟、回调和 `TP_DISPATCH_PROCESS_ONLY` 调度模式。按 TP ABI 返回的大小和对齐分配存储，再调用 `can_iso_tp_manager_create_in_storage`。
3. 调用 `uds_tp_adapter_attach(adapter, manager, tp)` 关联双方管理器。每个适配器只关联一次。此时还没有端点路由。
4. 对每条 Link，先调用 `can_iso_tp_init_defaults`，再设置寻址、CAN ID、N 定时器、流控、填充、接收缓冲区和回调。调用 `can_iso_tp_manager_add_channel_in_storage`，取得该 Link 的指针。
5. 分别调用 `uds_tp_adapter_bind(adapter, 1, physical_link, TP_PHYSICAL)` 和按需调用 `uds_tp_adapter_bind(adapter, 2, functional_link, TP_FUNCTIONAL)`。每条 Link 还需调用 `DL_BindLink` 指定使用的物理通道。
6. 按第 5 节调用 `uds_client_init_defaults`、填写 Client 配置、调用 `uds_client_create`。物理端点非零且唯一，不能与功能端点冲突。未使用功能路由可设为 0。请求容量至少 2 字节，响应容量至少 1 字节。
7. 通过 `DL_SetCallbacks` 注册 TP 管理器和帧回调。完成全部绑定后，依次执行 `DL_StartChannel`、`uds_manager_start`。首次手动处理或启动线程后关闭 Client 注册，增加 ECU 需在此之前完成。

### 7.3 回调连接表

| 接收配置的位置 | 要填的值或函数地址 | 用途 |
|---|---|---|
| UDS 和 TP Manager 的 `get_time_us` | `DL_GetTimeUs` | 同一单调微秒时基，保证绝对截止时间可比较 |
| TP Manager 的 `user_context` | `adapter` | 供唤醒回调找回 UDS Manager |
| TP Manager 的 `wake_worker` | `uds_tp_wake_worker` | 通知 UDS 工作线程推进 TP |
| TP Manager 的 `L_Data_request` | `DL_L_Data_request` | 向 DL 提交单帧 |
| 物理和功能 Link 的 `N_USData_confirm` | `uds_tp_N_USData_confirm` | 按 Link、寻址类型和本地 token 完成发送 |
| 物理 Link 的 `N_USData_FF_indication` | `uds_tp_N_USData_FF_indication` | 多帧响应开始，供 P2 模式使用 |
| 物理 Link 的 `N_USData_indication` | `uds_tp_N_USData_indication` | 转发完整响应或接收错误 |
| DL 的回调上下文 | TP Manager 指针 | 交给 TP 进行逻辑通道路由 |
| DL 接收指示 | `can_iso_tp_manager_L_Data_indication` | 将 CAN 帧送到 TP |
| DL 发送确认 | `can_iso_tp_manager_L_Data_confirm` | 确认一次 CAN 帧发送 |

功能 Link 在示例中只发不收，两项接收回调为空。**DL 帧发送确认与整笔 UDS 请求的发送确认有不同的时点。** 只有 TP 完成整笔请求后，才通知适配器启动 UDS 响应等待。不要把每个 CAN 帧的确认直接接到 `uds_T_Data_confirm`。

### 7.4 改接自己的传输实现

只需包含 `uds.h`，按 `examples/main.c` 构造 `uds_transport_t`。`context` 是借用指针，生命周期要覆盖全部回调。`T_Data_request` 必填，`T_Data_cancel` 可选。若下层需要由 UDS 调度，成对填写 `process` 与 `next_deadline_us`，否则两者都留空。

| `T_Data_request` 返回 | 下层义务 |
|---|---|
| `UDS_SEND_ACCEPTED` | 可以借用发送 PDU。必须用原端点、原 token 调用一次 `uds_T_Data_confirm`，即使取消或发送失败也要收尾。确认后不再访问借用数据 |
| `UDS_SEND_BUSY` | 尚未接收请求，不得保存指针或发送确认。UDS 按重试间隔再次尝试 |
| `UDS_SEND_ERROR` | 拒绝提交，不产生确认。当前请求以传输错误结束 |

下层用 `uds_T_DataSOM_indication` 通知有效多帧开始，随后用 `uds_T_Data_indication` 传完整 PDU 或报告失败。单帧可直接上报完整 PDU。`transport_status=0` 表示传输成功。接收数据至少在回调返回前有效。自定义下层若只能上报完整响应，选择 `UDS_RESPONSE_COMPLETE` 并按最大响应的传输时间设置 P6。回调中不要同步等待事务、销毁对象或递归调用调度器。

## 8. 谁来循环调用 process

| 方式 | 应用负责什么 | 适合场景 |
|---|---|---|
| 原生工作线程 | 调用一次 `uds_manager_start`，随后提交请求。通过适配器统一推进 UDS 和 TP | PowerShell、C# 和常规 PC 工具 |
| 应用手动调度 | 不调用 `uds_manager_start`。应用事件循环反复调用 `uds_manager_process`，配合异步 API 取结果 | 外部时钟、已有事件循环的宿主 |

原生线程模式无需另起 TP Worker，也无需脚本定时调用 `process`。同一个 Manager 不混用两种模式。同步接口 `uds_client_request` 要求工作线程已启动。

手动模式的主循环可按以下步骤编写，参见 `tests/test_tp_integration.c`。

1. 处理外部输入、提交队列并调用 `uds_manager_process(manager)` 一次。该调用会先推进已注册的 TP，再处理 UDS 超时和待发任务。
2. 调用 `uds_client_get_result` 检查已提交事务。尚未完成时保持调度，不要在唯一的调度线程上阻塞等待。
3. 读取 `uds_manager_next_deadline_us(manager)` 和 `uds_manager_clock_us(manager)`。截止时间为**绝对微秒值**。已到期立即再处理，未到期最多等待两者之差。`UDS_NO_DEADLINE` 表示没有定时任务。
4. 下层事件、应用新请求、停止信号都应打断等待。手动模式由宿主提供可记住通知的唤醒事件，避免丢失检查与睡眠之间到达的通知。单独调用 `uds_manager_wake` 不会替宿主执行事件循环。

## 9. 结果、错误、取消和退出

### 9.1 判断返回值

先看 API 返回码，再决定能否读取输出参数。无效参数、忙、状态不允许等立即拒绝的路径可能没有写入 `result`。可用 `uds_get_error_string(rc)` 获得静态错误文本，无需释放。

| 返回码 | 含义与处理 |
|---|---|
| `0 UDS_OK` | 对请求结果表示肯定响应。对创建、提交或等待等 API 只表示该调用成功 |
| `1 UDS_NO_POSITIVE_RESPONSE` | 抑制肯定响应后静默到期，不能据此断定 ECU 执行成功 |
| `2 UDS_NEGATIVE_RESPONSE` | ECU 最终否定响应。查看 `result.nrc` 和原始报文 |
| `3 UDS_PENDING` | 尚无结果可提取，与报文中的 NRC `0x78` 属于不同概念 |
| `-1 UDS_E_INVALID`、`-3 UDS_E_MEMORY` | 检查参数、端点冲突、ABI、内存及可用路由槽 |
| `-2 UDS_E_BUSY` | 检查正在执行的事务、未取结果、物理保活或未完成的发送确认 |
| `-4 UDS_E_STATE` | 检查启动顺序、同步请求所需线程及手动 `3E` 与功能保活的冲突 |
| `-5 UDS_E_TRANSPORT` | 查看 `transport_status` 和 TP/DL 日志。下层调度回调故障时停止接收新事务，按关闭流程排空 |
| `-6 UDS_E_TX_TIMEOUT` | 提交或发送确认超时。检查下层忙、TP 流控和确认链路 |
| `-7 UDS_E_P2`、`-8 UDS_E_P2_STAR` | 普通或增强响应开始超时 |
| `-9 UDS_E_P6`、`-10 UDS_E_P6_STAR` | 普通或增强完整响应超时 |
| `-11 UDS_E_TOTAL_TIMEOUT` | 超过整笔事务时限，检查排队、分帧时间和重复 `78` |
| `-12 UDS_E_PENDING_LIMIT` | 匹配的 `78` 数量超过设置的非零上限 |
| `-13 UDS_E_CANCELLED` | 应用取消了本地事务，ECU 可能已经执行 |
| `-14 UDS_E_BUFFER` | 区分输出区不足和 Client 内部溢出，见下文 |
| `-15 UDS_E_DESYNC` | 当前 Client 失步，需要先排空旧事务 |
| `-16 UDS_E_PROTOCOL` | 例如匹配的负响应长度错误，或自动模式下会话响应长度错误 |
| `-17 UDS_E_STOPPED` | Manager 正在停止或故障后拒绝新请求 |
| `-18 UDS_E_WAIT_TIMEOUT` | 调用者等待结束，未自动取消事务 |

`uds_result_t` 的 `status` 为最终状态，`transport_status` 尽可能保留下层状态，`response_len` 表示最终响应长度，`pending_count` 为匹配的 `78` 次数，`nrc` 为最终 NRC。`transaction_id` 是本地编号，`elapsed_us` 单位为微秒，`reserved` 保留。不要把本地事务 ID 当成 ECU 响应中携带的标识。

### 9.2 两种缓冲区不足

- 当返回 `UDS_E_BUFFER` 且 `result.status != UDS_E_BUFFER` 时，DLL 已保存完整报文。按 `result.response_len` 扩大输出区，**只重调 `uds_client_get_result`**，不再发送请求。
- 当 `result.status == UDS_E_BUFFER` 时，响应已超过 Client 创建时的 `max_response_size`，完整数据没有保留下来。此时扩大调用方数组无法补回数据。检查 TP 接收容量和 Client 容量，按业务确认是否允许重新建立连接或重做请求。

### 9.3 取消、失步与恢复

调用 `uds_client_cancel` 后仍需取走事务结果。已有发送确认在途时，错误结果可能先于缓冲区释放出现。发送后超时、取消、接收错误等可能引起失步。通过 `uds_client_get_status` 查看 `desynchronized`、`active`、`result_ready`。

1. 停止对该 Client 提交新请求，取走结果，保证 TP/DL 继续处理已接受的工作和最终确认。
2. 根据 CAN 记录、ECU 行为和业务状态，确认旧响应已处理，且没有可能与下一条请求混淆的迟到响应。UDS 同 SID 响应无法仅凭本地 token 区分。
3. 在 Client 空闲后调用 `uds_client_recover`。它清除本地失步标记、会话和服务端时间记录，不排空总线，不恢复初始时间参数，也不发送任何服务。若返回 `UDS_E_BUSY`，继续检查未完成的义务。
4. 根据需要重新确认 ECU 状态、设置时间并建立诊断会话。对写入、擦除等有副作用的操作，先确认实际执行结果。

### 9.4 关闭顺序

参照 `DiagnosticHost.Dispose()`，由一个所有者负责关闭，不在底层回调中执行。

1. 停止业务提交，调用 `uds_manager_stop`，等待原生线程退出。所有使用句柄的业务线程须在销毁前结束访问。
2. 调用 `can_iso_tp_manager_request_stop`，保留 DL 和回调，继续由应用驱动 `can_iso_tp_manager_process`，查询状态直到 TP 停止。
3. 调用 `DL_StopChannel`，确认不会再有帧回调。再调用 `can_iso_tp_manager_dl_quiesced` 和 `can_iso_tp_manager_destroy`。
4. 调用 `DL_CloseChannel`、`uds_tp_adapter_destroy`、`uds_manager_destroy`。Manager 统一释放 Client。停止后的 Manager 不支持原地重启。
5. 调用 `DL_Shutdown`，释放宿主分配的存储，最后卸载各 DLL。销毁返回忙时保留资源并检查缺失的确认，不能伪造成功回调或强行卸载。


## 10. VS Code 调试与常见现象

以整合工程根目录打开 VS Code，选择 PowerShell x86 调试入口。脚本与原生 DLL 调试方法见 Application 使用说明。

| 现象 | 建议检查顺序 |
|---|---|
| DLL 加载或 ABI 校验失败 | 实际加载路径、x86/x64、依赖 DLL、三个 ABI 版本、结构体大小与对齐 |
| 能看到 `7C1` 发出、`7C2` 返回，仍报 P2 | 核对响应所属通道、方向、帧格式与时间。依次检查 DL 指示、TP Link 路由、FF 或完整 PDU 回调、适配器绑定、SID 和回显。查看 `unexpected_responses` 是否增加 |
| 只有长报文超时 | 检查确认时刻、FF 回调、P2/P6 模式、TP 流控、重组缓冲区和总时限 |
| 发出 `3E 80` 后没有 `7E 00` | `80` 设置了抑制肯定响应位，观察 CAN 发送及 `keep_alive_sent`、`keep_alive_failed`。发送计数无法证明所有 ECU 仍在会话中 |
| 调用后一直忙 | 检查上次异步结果是否已取、容量不足是否还需重取、内部保活是否正在执行以及发送确认是否已返回 |

## 11. 导出接口索引

本版共 37 个公开函数。签名、参数方向、返回值和调用约束见 `export/uds.h` 与 `export/uds_tp_adapter.h`。源码注释中 `[I]` 表示输入，`[O]` 表示输出，`[I/O]` 表示读取并更新所指对象。

| 用途 | 函数 |
|---|---|
| ABI 与错误说明 | `uds_get_abi_info`、`uds_get_abi_layout`、`uds_get_error_string` |
| 初始化 | `uds_manager_init_defaults`、`uds_client_init_defaults`、`uds_manager_create`、`uds_client_create` |
| 运行与释放 | `uds_manager_start`、`uds_manager_stop`、`uds_manager_destroy` |
| 调度与时钟 | `uds_manager_process`、`uds_manager_next_deadline_us`、`uds_manager_wake`、`uds_manager_clock_us` |
| 设置与查询 | `uds_client_get_timing`、`uds_client_set_timing`、`uds_client_set_keep_alive`、`uds_client_set_session`、`uds_client_get_status`、`uds_client_recover` |
| 请求与结果 | `uds_client_request`、`uds_client_request_async`、`uds_client_wait`、`uds_client_get_result`、`uds_client_cancel` |
| 下层通知 UDS | `uds_T_Data_confirm`、`uds_T_DataSOM_indication`、`uds_T_Data_indication` |
| TP 适配器管理 | `uds_tp_adapter_create`、`uds_tp_adapter_get_transport`、`uds_tp_adapter_attach`、`uds_tp_adapter_bind`、`uds_tp_adapter_destroy` |
| TP 回调入口 | `uds_tp_wake_worker`、`uds_tp_N_USData_confirm`、`uds_tp_N_USData_FF_indication`、`uds_tp_N_USData_indication` |


## 12. 测试与验证

原生单元测试可在本目录通过 `-DBUILD_TESTING=ON` 启用。独立复制时指定 `-DTP_INCLUDE_DIR=X:/SDK/TP/export`。集成测试在总工程根目录设置 `-DBUILD_INTEGRATION_TESTS=ON` 并直接链接正式 ISO_TP 目标。Linux 下也可设置 `TP_SOURCE_DIR=../TP` 后执行 `bash tests/run_gcc_tests.sh`。连接实际设备后还需验证硬件通信。
