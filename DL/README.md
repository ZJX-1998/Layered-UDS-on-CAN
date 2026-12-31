# UDS Data Link V2 — 通用设备抽象层

面向 Windows UDS 诊断/刷写 Tester。四种设备各自编译为独立 DLL，共享 **完全相同的公共头文件、17 个导出函数和公共管理逻辑**。不包含 UDS 服务、ISO-TP 状态机或 ECU 逻辑寻址判断。不链接 TP 或其他设备 DLL。

本版 DL ABI = 2；匹配 ISO-TP V9.1 的 TP ABI = 10、FD-enabled CAN frame = 76 字节。即使实际运行 Classic CAN 也采用此 ABI。不兼容旧 DL 接口和 Classic-only TP ABI。

## BCM 刷写接入

此次更新保留四种后端及 DL ABI 2。刷写沿用 Windows x86 的 Vector、Peak 或 Kvaser 通道。当前应用仅用 ControlCAN 枚举设备。运行前通过 Enumerate 核对设备、序列号、通道与波特率。

物理和功能 Link 共用所选物理通道。DL 只负责 CAN 帧收发与帧级确认，不判断下载块长度、诊断抑制响应或刷写结果。请在隔离的授权台架上确认功能地址的影响范围。固件及安全访问 DLL 由 [Application 层](../Application/BcmFlash.md) 管理，不放入 DL 目录。

## 1. 工程结构

```
DL/
├── CMakeLists.txt
├── export/
│   ├── Data_Link.h                  # 唯一公共 DL API，四个 DLL 公用
│   └── x86/Release/                # 四个适配 DLL（按架构和配置区分）
├── Common/
│   ├── dl_core.c                    # 设备无关的通道状态、路由、线程、TX 确认
│   ├── dl_backend.h                 # 设备适配私有接口 / vtable
│   ├── dl_platform.c/.h             # Windows 锁、事件、线程及 QPC
│   ├── dl_timing.c                  # 波特率及采样点计算
│   └── dl_exports.inc               # MSVC x86 stdcall 无修饰别名
├── Peak/
│   ├── CMakeLists.txt               # DL_Peak.dll
│   ├── source/DL_Peak.c             # PCAN-Basic 适配
│   ├── source/pcan_api.c/.h          # PCANBasic.dll 动态加载
│   └── lib_Device/                  # 原厂头文件、资料
├── Vector/
│   ├── CMakeLists.txt               # DL_Vector.dll
│   ├── source/DL_Vector.c           # XL Driver Library 适配
│   ├── source/vector_api.c/.h        # vxlapi/vxlapi64.dll 动态加载
│   └── lib_Device/
├── ControlCAN/
│   ├── CMakeLists.txt               # DL_ControlCAN.dll
│   ├── source/DL_ControlCAN.c       # VCI 适配及设备引用计数
│   ├── source/controlcan_api.c/.h    # ControlCAN.dll 动态加载
│   └── lib_Device/
├── Kvaser/
│   ├── CMakeLists.txt               # DL_Kvaser.dll
│   ├── source/DL_Kvaser.c           # CANlib adapter
│   ├── source/kvaser_api.c/.h       # canlib32.dll dynamic loading
│   └── lib_Device/
├── tests/                           # 共用测试、设备模拟、TP 联调
└── examples/                        # 通用 DLL 动态装载枚举例程
```

```
          PowerShell / C# / C++ / 其他调用程序
                │                 │
    公共 TP API│                 │ 公共 Data_Link.h / ABI 2
                ▼                 ▼
         ISO_TP.dll        DL_Peak.dll / DL_Vector.dll / DL_ControlCAN.dll / DL_Kvaser.dll
                │                 │
                ├── L_Data_request、get_time_us 函数指针 ──► DL
                ◄── L_Data_indication、L_Data_confirm ─────┤
                                  │
                      Common/dl_core.c  (每个 DLL 各自编译)
                                  │ dl_backend 私有接口
                       ┌──────────┼───────────┬───────────┐
                       ▼          ▼           ▼           ▼
                     PCAN        XL          VCI        CANlib
                       │          │           │           │
                    PCANBasic    vxlapi     ControlCAN  canlib32
```

一条物理 CAN 通道可以绑定多个 TP Link，包括多个物理寻址 Link 及功能寻址发送 Link。DL 只把 Link 映射到物理 handle；收到的原始 CAN frame 交给该物理总线的 TP Manager。TP 根据寻址配置识别逻辑通道；DL 不解析 CAN ID 的诊断意义，也不知道 3E、22、36 等 UDS 服务。不同物理总线使用独立 TP Manager 是推荐方式。

每个 DL DLL 内最多 32 个物理 handle、1024 个 TP Link 绑定。每条物理总线保留最多一个未完成 TX，避免相同帧的确认歧义；多个 Link 可并发进行 TP 状态机处理，但实际 CAN 帧使用总线仲裁。不同 DLL 拥有独立管理器，可同时加载。

## 2. 编译

推荐 VS2022（MSVC C11）+ CMake 3.21 或更新版本。根目录仅配置公共源及四个适配器子目录，不需要额外 cmake 文件夹。

```powershell
# Windows 32 位（使用 32 位 PowerShell）
cmake -S . -B build32 -G "Visual Studio 17 2022" -A Win32 -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON
cmake --build build32 --config Release
ctest --test-dir build32 -C Release --output-on-failure

# 或者 64 位
cmake -S . -B build64 -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
cmake --build build64 --config Release
ctest --test-dir build64 -C Release --output-on-failure
```

Release 输出目录：`export/x86/Release/` 或 `export/x64/Release/`。

| 工程输出 | 厂商运行时 DLL（需匹配进程位宽） |
|---|---|
| DL_Peak.dll | PCANBasic.dll |
| DL_Vector.dll | Win32 vxlapi.dll / x64 vxlapi64.dll |
| DL_ControlCAN.dll | ControlCAN.dll |
| DL_Kvaser.dll | canlib32.dll (x86 / x64) |

安装对应设备驱动，保证调用程序、TP DLL、DL DLL、厂商 DLL 位数一致。厂商 DLL 优先从本适配 DLL 的目录加载；若该文件不存在，再使用 Windows 安全默认 DLL 搜索目录，不从任意当前工作目录搜索。建议将正确架构的 SDK DLL 放在相应适配 DLL 旁。厂商 DLL 及其依赖需合法安装。DL_ControlCAN 命名特意与厂商的 ControlCAN.dll 区分。

单独编译 DL 时可用 `-DTP_INCLUDE_DIR=X:/SDK/TP/export` 指定公共头文件目录，默认使用相邻 TP 的 export。四个厂商目标可独立开关。跨层测试在整合工程根目录启用 `BUILD_INTEGRATION_TESTS`。

Windows 示例不链接任何厂家库，也不链接 TP，使用相同的 GetProcAddress 接口：

```powershell
.\build32\examples\Release\dl_example.exe "$PWD\export\x86\Release\DL_Peak.dll"
.\build32\examples\Release\dl_example.exe "$PWD\export\x86\Release\DL_Vector.dll"
.\build32\examples\Release\dl_example.exe "$PWD\export\x86\Release\DL_ControlCAN.dll" 4 0
```

## 3. 设备能力

| 功能 | Peak | Vector | ControlCAN（本版旧 VCI SDK） | Kvaser |
|---|---|---|---|---|
| 自动枚举 | 附加通道列表 | XL driver config 的 CAN 通道 | 无此 SDK 接口 | CANlib channel list |
| 显式指定设备探测 | 不需要 | 不需要 | type + index，OpenDevice + ReadBoardInfo | 不需要 |
| Classic CAN | 支持 | 支持 | 支持 | 支持 |
| ISO CAN FD | 设备支持时 | 设备支持时 | 不支持 | 设备支持时 |
| Non-ISO CAN FD | 本版未实现 | 设备报告支持时 | 不支持 | 设备报告支持时 |
| 独立 TX 完成事件 | PCAN Echo | Classic TX_COMPLETED / FD TX_OK | 无 | CANlib TXACK |
| 驱动报告的发送计数 | 不使用 | 不使用 | 显式 opt-in | 不使用 |
| RX 唤醒 | PCAN_RECEIVE_EVENT | xlSetNotification | 1 ms 目标轮询间隔 | CANlib event |
| 多物理通道 | 各自初始化 | 每物理通道独立 XL port | 同一设备共享 OpenDevice 引用 | 独立 CANlib handle |
| Listen-only | 参数支持时 | 驱动支持时 | Mode=1 | 设备支持时 |

能力旗标仅表示适配器的实现能力上限，具体硬件能力参考枚举记录、驱动版本及 Init 结果，不能将此表作为真实设备兼容性认证。

### PCAN
通过 `PCAN_ATTACHED_CHANNELS_COUNT` 和 `PCAN_ATTACHED_CHANNELS` 获取实际设备，不扫描所有假想句柄。要求驱动支持 `PCAN_ALLOW_ECHO_FRAMES`、`PCAN_RECEIVE_EVENT`。根据提供的 PDF，Echo 参数需要 PCAN-Basic ≥4.6.0，相关驱动至少 4.3。实际版本和硬件仍须确认。Init 调用 CAN_Initialize/FD，本设备在 Init 时即开始接收；Start 启动公共线程。Stop 调用 CAN_Uninitialize，不自动恢复 bus-off。

### Vector
使用所附 vxlapi.h 中的经典 `xlGetDriverConfig` / `xlOpenPort` 接口（支持其固定配置表范围），允许 Virtual CAN，排除非 CAN 通道。单通道 mask 作为本 DLL 的不透明 id；热插拔后必须重新枚举。Init 需要完整初始化权限，不借用其他程序已配置的速率。Classic 用 V3、CAN FD 用 V4；FD 本版使用 80 MHz 时序候选计算，驱动最终判定是否接受；真实硬件时钟、输出模式及 FD flags 必须实机验证。接收通知由 XL port 管理。Classic TX_REQUEST、FD TX_REQUEST 不是发送完成，不用于确认。FD TX_ERROR 保守地触发通道故障。

### ControlCAN
提供的旧版 ControlCAN.h 没有自动枚举或独立硬件发送完成事件。必须显式指定设备类型（本版仅支持手册 SJA1000 BTR 配置的 VCI_USBCAN1=3、VCI_USBCAN2/2A=4）和设备索引，例如 4,0。枚举会短暂打开设备、读取板卡信息、关闭设备；已由本 DLL 打开的同一台设备共享内部引用，不再次 OpenDevice。其他应用占用时，探测可能失败。每个 CAN 通道具有自己的 InitCAN、StartCAN、ResetCAN；最后一个引用关闭时才 CloseDevice。

USBCAN-E-U、2E-U、4E-U 等在手册中需要特殊 VCI_SetReference 配置。本版有意不猜测寄存器及采样点，返回 DL_NOT_SUPPORTED；待实际设备型号确定后可在此适配器中扩展。CAN FD 需要新的厂商 SDK。

默认 `DL_TX_CONFIRM_VERIFIED` 下，ControlCAN 拒绝普通发报初始化。若确实要用旧 VCI SDK，应明确设置 `tx_confirm_mode = DL_TX_CONFIRM_DRIVER_REPORTED`；此时只在 VCI_Transmit 返回恰好 1 时报告成功并单独统计 `tx_driver_reported`，不计入 `tx_confirmed`。该模式使用单次发送 SendType=1，避免自动重发导致长时间阻塞。但 SDK 同步调用的真实最大阻塞时间和实际发送计数语义依赖设备/驱动，不能保证硬实时或严格独立硬件确认。**建议正式刷写优先使用 PCAN 或 Vector 验证模式，ControlCAN 降级模式先在台架验证。**

### Kvaser
CANlib 运行时自动枚举通道，使用设备描述、硬件序列号及设备内通道编号进行定位。CANlib 的全局通道索引加 1 作为 DL ID。Init 独占打开 CANlib handle 并配置时序；Start 执行 canBusOn，Stop 执行 canBusOff，Close 释放 handle。使用硬件 TXACK 作为发送成功确认，CANlib event 唤醒公共线程。支持符合硬件能力的 Classic CAN、ISO / non-ISO CAN FD 和 listen-only。实际设备及驱动兼容性需台架验证。详见 [Kvaser README](Kvaser/README.md)。

## 4. 17 个统一接口

| 接口 | 用途 |
|---|---|
| DL_GetAbiInfo | 校验 DL 和 TP ABI、结构大小、指针位宽 |
| DL_GetCapabilities | 获取适配器名称和能力位 |
| DL_InitDefaults | 填充通道默认配置 |
| DL_EnumerateChannels | 枚举物理 CAN 通道，可选手工探测设备 |
| DL_OpenChannel | 依据不透明 channel_id 获取/保留物理资源 |
| DL_InitChannel | 配置实际硬件、波特率、模式、确认策略 |
| DL_SetCallbacks | 注册 TP Manager 和两个接收/确认函数指针 |
| DL_BindLink | 把一个 TP Link 绑定到物理通道 |
| DL_StartChannel | 启动物理通道及公共后台线程 |
| DL_StopChannel | 停止新请求、有限 drain 确认、退出线程并停止硬件 |
| DL_CloseChannel | 关闭资源、解除所有 Link 绑定 |
| DL_Shutdown | 全部通道关闭后释放厂商库 |
| DL_L_Data_request | TP → DL CAN 帧发送请求 |
| DL_GetTimeUs | TP 和 DL 使用同一单调微秒时钟 |
| DL_GetStatistics | 统计软状态、发送/接收、错误 |
| DL_GetChannelStatus | 统一生命周期、总线状态、原生状态码 |
| DL_GetErrorText | 将该 DLL 的原生驱动状态码转换为文本 |

所有公开接口在 Windows 使用 stdcall 调用约定；x86 MSVC 同时导出不修饰别名，MinGW x86 配置 add-stdcall-alias。x64 使用 Windows x64 ABI。所有 ABI 结构使用默认对齐，不使用 Pack=1；用 DL_GetAbiInfo 验证 P/Invoke 布局。指针由调用程序持有，不能在不同位数进程之间直接传递。

## 5. 统一调用顺序

### 5.1 枚举、打开、初始化

不需要区分厂商 DLL 的函数名字，也不需要在 UDS 脚本里加载厂商头文件。

```c
struct DL_AbiInfo abi;
struct DL_Capabilities caps;
struct DL_ChannelInfo channels[32];
struct DL_DeviceSelector selector = {4, 0};
struct DL_ChannelConfig config;
DL_Handle_t* handle = NULL;
uint32_t count, status;

/* 每步必须检查返回值（以下展示顺序，省略实际错误跳转）。 */
DL_GetAbiInfo(&abi, sizeof(abi));
DL_GetCapabilities(&caps);
DL_EnumerateChannels((caps.flags & DL_CAP_MANUAL_ENUM) ? &selector : NULL,
                     channels, 32, &count, &status);
/* 必须确认 count > 0，并选择匹配设备的真实 channel_id。 */
DL_OpenChannel(channels[0].channel_id, &handle, &status);
DL_InitDefaults(&config);
config.can_mode = DL_CLASSIC_CAN;
config.arbitration_bitrate = 500000;
config.arbitration_sample_point_permille = 875;
config.tx_confirm_timeout_ms = 1000;
if (caps.flags & DL_CAP_DRIVER_REPORTED_TX) {
    /* 只有明确接受旧 SDK 的降级语义时才执行。 */
    config.tx_confirm_mode = DL_TX_CONFIRM_DRIVER_REPORTED;
}
DL_InitChannel(handle, &config, &status);
```

`DL_EnumerateChannels(selector,NULL,0,&count,&status)` 可先查询数量，随后动态分配数组。输出标识不是 0 起始或 1 起始序号，不应该保存为永久硬件地址；重新插拔设备后重新枚举。枚举过程设备数量变化时可能返回 DL_BUSY 或驱动错误，重新查询。

默认配置：Classic CAN、仲裁速率 500k、采样点 87.5%；FD 数据速率 2M、采样点 80%（仅在 FD 模式用到）；BRS=0、listen_only=0、verified TX、确认超时 1000 ms。采样点单位 permille，例如 875。时序求解要求精确波特率和采样点误差 ≤10 permille，SJW=1 TQ。具体硬件还可能限制参数，Init 会返回失败，不自动换用其他速率。DL 确认超时是处理驱动失去确认的故障保护，不等于 TP N_As/N_Ar、UDS P2/P2*。

生命周期：

```
OPEN -> INITIALIZED -> RUNNING -> STOPPING -> STOPPED -> Close
                          │                       ▲
                          └──── FAULT ── Stop ─────┘
```

PCAN/Vector/Kvaser 在 Open 阶段仅保留资源并检查通道标识，因为原厂实际初始化依赖 CAN 模式；ControlCAN 此阶段打开物理设备并获得引用。Init 预校验失败时仍处于 OPEN，可修正配置；实际进入后端 Init 后的任何失败置 STOPPED，应 Close 清理并重新 Open。Close 失败必须保留 handle 重试，不要释放引用或卸载 DLL。Stop 失败可能是硬件未停止，先查询状态和错误统计后重试，不要恢复发送。

### 5.2 TP 函数指针连接

PowerShell 使用 LoadLibrary/GetProcAddress 或等价 P/Invoke 取三个指针、设置到对方配置，不需要 DL 或 TP 动态库链接另一方。

```c
struct can_iso_tp_manager_init_t tp_config = {0};
struct DL_Callbacks callbacks;

/* 实际在 PowerShell 中通过 GetProcAddress 获取两项地址。 */
tp_config.L_Data_request = DL_L_Data_request;
tp_config.get_time_us = DL_GetTimeUs;
tp_config.scheduler.dispatch_mode = TP_DISPATCH_PROCESS_ONLY;

/* 用 V9.1 公开 API 创建 TP Manager，并配置 TP Links。
 * 此处 manager/link 由调用方创建，省略 TP 初始化细节。
 */
callbacks.manager = manager;
callbacks.L_Data_indication = can_iso_tp_manager_L_Data_indication;
callbacks.L_Data_confirm = can_iso_tp_manager_L_Data_confirm;

DL_SetCallbacks(handle, &callbacks);
DL_BindLink(handle, physical_link1);
DL_BindLink(handle, physical_link2);
DL_BindLink(handle, functional_link);
DL_StartChannel(handle);
```

TP 层及 DL 层完全独立：上层只传入 native 函数地址。DL 的启动后无需 PowerShell 不断调用 DL 接收接口；公共后台线程负责 RX 和 TX 确认。TP 的 `can_iso_tp_manager_process` 仍由上层定时调度（参考 TP 库文档及其 next_deadline/wakeup 接口）。UDS 的 P2、P2*、S3、TesterPresent 等仍由 UDS/上层管理。

同一物理通道内多个 Link 的发送经 Link→handle 路由到同一物理 CAN 总线，TP 调度返回 BUSY 时按 TP 规则重试。功能寻址3E80是否可在刷写过程中发送，由 UDS 服务规则及 ECU 支持决定，DL 不做业务判断。

### 5.3 停止、关闭、卸载

1. 上层停止接受新的 UDS/TP 请求，调用 `can_iso_tp_manager_request_stop` 并继续 process、消费确认，直到 TP stopped。
2. 调用 `DL_StopChannel(handle, drain_ms)`，等待公共接收线程结束及硬件停止；未确认 TX 会报告非零 error。drain 只限制等待确认的时间，不是线程调度、驱动 API 或应用回调的硬实时上限。
3. 调用 `DL_CloseChannel(handle)`；所有绑定自动解除。确认成功后 handle 不再有效。
4. 告知 TP `can_iso_tp_manager_dl_quiesced`，再销毁 TP Manager 和 Link 的 storage。
5. 所有物理通道关闭后 `DL_Shutdown()`；成功后才允许 FreeLibrary。

同一 handle 生命周期调用必须由应用串行执行，禁止在 DL 回调中 Stop/Close/Shutdown。TP Manager 和 Link 的 storage 必须活到 DL worker 完全退出并解绑之后。callback 不能等待自身 TP/DL 工作完成，禁止把回调内借用的 frame 指针保留到回调返回以后。

## 6. 状态、故障及扩展

`DL_GetChannelStatus` 返回统一的 state、bus_state 和 pending；driver_status 仅是诊断上下文，不能跨厂商解释。Vector 的 ChipState 和 CAN 错误在本适配器以 0x10000/0x20000 标签编码，以便 DL_GetErrorText 区分 XLstatus。ControlCAN 的错误查询和 Vector 的 ChipState 是最近观测值，UNKNOWN 不表示总线正常。DL_GetStatistics 的 tx_confirmed 与 tx_driver_reported 分开，pending 当前最多为 1。

每个成功受理的发送请求保留原 frame、token，并且恰好一次反馈已确认或未确认。错误确认仅表示没有可靠的成功确认，不保证帧没有发到总线上。独立确认丢失、错配、RX overrun、bus-off、TP 事件队列溢出均采取保守故障锁存，防止后续帧被错误关联。停止并关闭后才能重新打开恢复。不为驱动错误自动重试已接受的 TX，避免刷写数据重复发送。

新增设备（例如基于另一个 SDK 的 ZLG CAN FD）只需新建独立目录，实施 `Common/dl_backend.h` 私有操作表，再调用根 CMake 的 `dl_add_backend`。不改公共 Data_Link.h、TP、UDS 或其他适配器，除非确实需要新增公共能力。私有后端的读操作返回统一 RX_FRAME / TX_DONE / EMPTY / WARNING / OVERRUN / FATAL，写操作返回 PENDING / REPORTED / BUSY / EXPIRED / ERROR，公共层保证同一生命周期与回调约定。

## 7. 验证范围

Linux 运行 `bash tests/run_tests.sh ../TP/export` 可使用模拟驱动。第二个参数可传构建后的 libISO_TP.so 绝对路径。Windows 实机仍需检查驱动版本、初始化权限、CAN 速率、发送确认和拔插恢复。ZLG 目录保留 SDK，尚未注册为独立后端。
