# 通用 UDS 诊断流程执行框架

## 屏幕输出与文件日志

已安装 BCM 刷写功能时，本次脚本更新无需编译。使用 `-NoFileLog` 可在单次调用中关闭文件日志。控制台消息、异常、进度和枚举返回的通道对象均保留。

| 模式 | 默认文件输出 | 加上 `-NoFileLog` |
| --- | --- | --- |
| Validate | 无 | 无 |
| Enumerate | Enumerate-*.log | 不创建文本日志，不打印文件路径 |
| Run | Run-*.json | 不创建报告，不打印报告路径 |

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak -NoFileLog
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM -NoFileLog
```

`-NoFileLog` 优先于 `-LogDir`，不会创建日志目录或清理已有文件。未启用该开关时，文件默认保存在 `Application/logs`。

刷写进度从每段 `74` 的下一行开始，在控制台末行动态刷新。开启 `-ShowTransferData` 后，先清除临时进度，再打印完整的 TX 或 RX，然后在末行恢复进度。每段结束时在 `37` 前保留一次最终进度。检测到标准输出重定向时仅保留每段的结束或失败进度。

刷写时默认隐藏正常的 `36` 请求和对应的 `76` 响应。加上 `-ShowTransferData` 可逐块查看 TX/RX。失败块的请求、实际响应、错误信息和下载进度在两种模式下均可见。`27` 仍按正常 TX/RX 输出。

`-ShowTransferData` 与 `-NoFileLog` 可单独使用或组合使用，详见 [BCM 日志示例](BcmFlash.md)。开启文件日志时，JSON 保留完整的 `RequestHex`、`ResponseHex` 和原有响应字节。请妥善保管含 Seed、Key、固件、VIN 或序列号的报告和终端记录。

## 首次安装与构建

增量包以工程根目录为起点，直接合并并替换同名文件，保留本地配置及其他工作流。重新构建 x86 UDS 库，再重启 Windows PowerShell x86。

```powershell
cmake --preset x86
cmake --build --preset x86-release
```

### BCM 刷写

详见 [五阶段刷写、资源和故障恢复说明](BcmFlash.md)。`BcmFlash` 固定选择 BCM，省略 `-Ecu`。离线检查执行 `.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash`，不加载厂商 DLL。实际刷写前必须核对扇区、编程前提与台架隔离。功能广播可能影响同一总线上的其它 ECU。

| 公共模块 | 使用方式 |
| --- | --- |
| scripts/FileParser | 点加载 FirmwareParser.ps1，使用 Read-FirmwareImage 读取 S-Record 或 Intel HEX。FirmwareImage.cs 负责字节和地址校验 |
| scripts/Security | SecurityAccess.ps1 调用供应商接口，SecurityAlgorithm.cs 负责 x86 cdecl 绑定和模块释放 |
| scripts/Flash | FlashTransfer.ps1 负责资源检查、擦除计划、按段 34/36/37 和传输进度 |
| scripts/UdsDiagnostics.ps1 | Invoke-UdsBatch 增加 AddressingType、SuppressPositiveResponse 和 TimeoutMs。Invoke-UdsExchange 负责单目标回显检查及报告 |
| workflows/BcmFlashWorkflow.ps1 | 供应商专用顺序、固定指纹、阶段边界及异常处理 |

工作流可在字面量表声明 `FunctionalRequests = $true` 申请功能发送端点，与保活开关独立。声明 `FlashPackage` 时加载刷写公共模块，并将已校验资源通过流程作用域的 `$WorkflowResources` 传给入口函数。普通流程保持原有三参数入口。功能请求只指定一个物理响应归属客户端，不能向同一组每个 ECU 重复发送广播。使用 `-SuppressPositiveResponse` 时请求内应已设置子功能高位，返回状态 `Suppressed` 表示等待期内未收到响应。

## 快速开始

在工程根目录运行以下命令。省略 `-Mode` 时默认执行 `Validate`，无需编译或连接硬件。

```powershell
.\Application\UdsClient.ps1
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu TBOX
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM,ABS,TBOX
```

读取 VIN 的示例为 `Template`。执行时向选定 ECU 发送 `22 F1 90` 读取 VIN，要求响应为 `62 F1 90` 加 17 字节 VIN。模板不切换会话、不写入数据。请先核对设备、地址及 ECU 在当前会话下对该 DID 的支持情况。

### 运行模式

| 参数 | 运行范围 |
|---|---|
| `-Mode Enumerate` | 枚举物理通道，可用 -Backend 筛选。不加载任何流程 |
| `-Mode Validate` | 默认模式，检查全部配置和引用关系 |
| `-Mode Validate -Workflow 名称` | 额外检查指定流程的声明、目标和 PDU 容量，只显示本次选定路由。不会执行流程函数 |
| `-Mode Run -Workflow 名称` | 连接选定的物理通道并执行指定流程，必须显式指定流程名 |

所有流程先检查三份 JSON 的完整性。无关硬件未接入不会阻止选定流程，其他记录中的配置错误仍会汇总并阻止启动。运行时只注册所选 ECU、相应的物理通道和设备，同一通道和后端只注册一次。若一台设备还有其他未使用通道，驱动快照可能包含这些端口，只有选定的通道才会打开。单独执行 Enumerate 可以查看全部设备。

### 增加一个诊断流程

1. 在 `Application/workflows` 复制 `TemplateWorkflow.ps1`，例如重命名为 `ReadVinWorkflow.ps1`。将文件里的 `Invoke-TemplateWorkflow` 改为 `Invoke-ReadVinWorkflow`，同步修改函数注释。文件名的前缀就是 -Workflow 参数值，无需登记到主脚本。
2. 修改顶部的 `$WorkflowDefinition`。保留 `RequiredEcus = @()` 时，由调用者通过 `-Ecu TBOX` 或 `-Ecu BCM,TBOX` 指定目标。改为 `RequiredEcus = @('TBOX')` 后固定目标，运行时省略 -Ecu。名称大小写不敏感，重复和不存在的目标均会报错。
3. 按最大完整请求或响应长度设置 MinimumPduCapacity，计入 SID、DID 等 UDS 字节，不包含 TP 帧头。通用缓冲区下限为 2 字节，读取 17 字节 VIN 至少 20 字节。每个选中 ECU 都须满足流程要求，推荐保留默认容量。
4. 保留入口参数 `$Clients, [string[]]$EcuNames, $Journal` 的名称和顺序。在函数体内替换 UDS 请求、响应检查及解码逻辑。每个步骤都要检查 State、必要的响应头和长度。写入、清除等会改变状态的操作应在流程内明确确认。框架不会为自定义脚本自动推断或执行写入确认。
5. 复制模板后，可用以下命令检查单目标和多目标配置。只有增加新设备、通道或 ECU 时才需要扩展对应配置。

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow ReadVin -Ecu TBOX
.\Application\UdsClient.ps1 -Mode Validate -Workflow ReadVin -Ecu BCM,TBOX
```

示例中的 ReadVin 是自行复制后的流程名。PowerShell 窗口直接调用脚本时可用逗号传入多个 ECU。使用 powershell.exe -File 时建议只传单个 ECU，多个目标请在 PowerShell 中直接调用脚本。

文件名须以英文字母开头，只含英文字母、数字和下划线，结尾是 Workflow.ps1。脚本顶部只允许一个静态声明表，之后可以定义入口和本地辅助函数。声明表只能包含字面值，不要在函数外写诊断调用。流程是本机受信任的 PowerShell 代码，仅运行经过检查的文件。工作流加载器会检查文件结构，离线检查不验证函数体的实际业务行为。

### 流程接口

| 参数或结果 | 用法 |
|---|---|
| $Clients | 按 ECU 名索引的已启动客户端 |
| $EcuNames | 本次选中的 ECU 名称数组，保留传入顺序，使用配置中的标准大小写 |
| $Journal | 传给 Invoke-UdsBatch 的共享事务列表。默认在 finally 中保存报告。使用 -NoFileLog 时仅保留当前批次，跨批次需要的数据由工作流单独保存 |
| Invoke-UdsBatch | 先批量提交同一请求，再收集响应。EchoByteCount 是 SID 之后要匹配的回显字节数，10 03 用 1，单个 DID 的 22 或 2E 用 2 |
| $results[$name] | State、Response、NRC、Pending、Transport、ElapsedUs、Detail 等字段。Pending 由 UDS 层统计，收到 0x78 时不需要脚本重新提交 |

同一客户端的下一步请求应在上一步完成后提交。对多 ECU 执行相同请求时可使用一次批量调用。使用不同请求时可以按 ECU 分组。模板在处理完整批次后汇总失败，主机负责停止通道、释放资源并保存部分结果。

下面的命令会连接真实设备，只用于支持相应 DID 的控制器。

```powershell
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu TBOX
```

## 离线检查配置

先备份 Application 文件夹。使用新版脚本时，保留本机已配置好的三份 JSON，或用 -ConfigDir 指定原配置目录。随包 config 仍是示例，使用 Vector1、Vector2 和 Vector3 作为物理通道别名。自定义别名不需要改回示例值。

从工程根目录运行下面的命令。Validate 支持 32 位或 64 位 PowerShell，无需编译 C#、加载 DL、TP、UDS 库或连接 CAN 设备。检查过程不改配置、不创建日志、不发送请求。VS Code 模板也提供了独立的 Validate 启动项。

```powershell
.\Application\UdsClient.ps1 -Mode Validate
.\Application\UdsClient.ps1 -Mode Validate -ConfigDir .\Application\tests\profiles
```

成功时控制台列出每个 ECU 对应的通道、设备、后端和序列号，最后显示 [VALIDATE] PASS。失败时逐条输出 [ERROR]，最后抛出包含错误总数的异常。使用 powershell.exe -File 运行时，正常完成返回 0，未捕获的校验异常返回非零。

| 检查范围 | 主要内容 |
|---|---|
| physical_devices.json | 设备别名唯一、驱动后端受支持、序列号为字符串 |
| physical_channels.json | 通道别名唯一、设备引用有效、通道标签和波特率合法、相同端口筛选条件没有重复分配 |
| ecus.json | 控制器名称唯一、PhysicalChannel 引用已定义的通道、每条配置通道至少有一个 ECU，流程所需目标由相应流程声明 |
| 地址和参数 | 检查 Tx、Rx、Functional 的格式及范围、同一通道的 CAN ID 冲突、PduCapacity、Uds / Tp 字段和取值。启用功能请求或功能保活的客户端可在同一通道共享功能 ID |

举例来说，如果 physical_devices.json 中的设备名是 Vector_A，physical_channels.json 中引用该设备的通道名是 BodayCAN，那么 ecus.json 中的 PhysicalChannel 应填写 BodayCAN。若误填设备名，输出会给出该设备的候选通道。

```text
[ERROR] ecus.json Clients[0] ECU 'BCM' - PhysicalChannel 'Vector_A' is a device alias. Channels on this device: BodayCAN.
```

通道和设备表的 record 从 1 开始计数，Clients 数组下标从 0 开始。缺失或无法解析的文件会单独报错，其他文件仍会继续检查。修好文件后需再次运行，以检查之前无法解析的内容和依赖它的引用。硬件实际存在、序列号是否匹配、驱动是否可用、车辆接线是否正确，均需另行核实。

Run 自动执行同一套检查，通过后复用本次配置。校验失败会在加载主机、打开端口、创建诊断报告之前停止。Enumerate 独立运行，配置有误时仍可枚举。未引用的备用设备可以保留，已配置的每条物理通道至少要关联一个 ECU。

## 物理设备和物理通道配置

| ECU | 通道别名 | 物理设备 | Vector 序列号 | 通道 | 请求 ID | 响应 ID | 功能 ID |
|---|---|---|---|---|---|---|---|
| BCM | Vector1 | Vector_A | 100 | CAN 1 | 0x7C1 | 0x7C2 | 0x7DF |
| ABS | Vector1 | Vector_A | 100 | CAN 1 | 0x18DA0BF9 | 0x18DAF90B | 0x18DBFFF9 |
| TBOX | Vector2 | Vector_B | 101 | CAN 1 | 0x7C3 | 0x7C4 | 0x7DF |
| ICM | Vector3 | Vector_C | 102 | CAN 1 | 0x7C5 | 0x7C6 | 0x7DF |

- `config/physical_devices.json` 每台设备登记一次。Name 是设备别名，Backend 选择驱动，Serial 是 Enumerate 返回的序列号字符串。使用引号保留前导零。没有可用序列号时可填空字符串，此时其余条件必须唯一匹配。
- `config/physical_channels.json` 每个物理通道登记一次。Name 是通道别名，PhysicalDevice 引用设备别名，DeviceLabel 和 ChannelLabel 取自 Enumerate。DeviceLabel 是驱动返回的标签，同一台设备的不同通道可以返回不同标签。Bitrate 的单位为 bit/s。不能在这里覆盖 Backend 或 Serial。
- `config/ecus.json` 通过 Clients 中的 PhysicalChannel 引用物理通道的 Name。Tx、Rx、Functional 使用十六进制字符串。ID 超过 0x7FF 时使用扩展帧。每个 ECU 可覆盖 Uds、Tp 中的任意单项，以及独立的 PduCapacity。
- `-ConfigDir` 可选择另一整套配置目录。测试使用独立的 `Application/tests/profiles`，避免本地车辆配置变更影响回归测试。
- 默认情况下，日志保存在 `Application/logs`，可使用 `-LogDir` 更改。Validate 只输出到控制台，Enumerate 输出文本和通道对象，Run 在进入诊断阶段后输出 JSON，记录 Mode、Workflow、Targets、Error、Routes、Requests 和 Enumeration（Backends、Devices、Channels、Summary）。日志可能包含序列号、诊断地址和配置数据。

### 从 ECU 找到物理通道

例如 TBOX 的 PhysicalChannel 为 `Vector2`。程序在物理通道表查到 `Vector2` 引用 `Vector_B`，在物理设备表查到它使用 Vector 后端和序列号 `101`，并用该序列号、DeviceLabel 与 ChannelLabel 选择唯一端口。随包通道表中的设备标签是匹配字符串，实际值以驱动枚举结果为准。

Run 仅加载所选通道引用的后端，每个后端只注册一次。DL_EnumerateChannels 先查询数量，有通道时再填充记录，两次调用共同构成一份快照。重新运行脚本会刷新快照。默认配置只使用 Vector，因此执行模板不需要 Peak 模块。

Enumerate 按 `-Backend` 选择去重后的扫描列表，默认依次查询 Peak、Vector 和 ControlCAN。设备和通道配置仅用于关联本地别名。配置缺失或无效时仍会扫描。匹配不唯一或同一端口被多个别名占用时，相应别名留空，原始标签和序列号仍可查看。只枚举 Vector 时可运行以下命令。

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Vector
```

ControlCAN 仍仅支持 Enumerate。诊断模式支持 Vector、Peak 和 Kvaser（Classic CAN）。设备和通道别名各自唯一，匹配时忽略大小写。序列号按字符串精确匹配。若一个端口被重复分配给不同通道，或筛选后找不到唯一端口，启动会终止。多个 ECU 共享同一物理通道时，让它们的 PhysicalChannel 引用相同的通道名。

在 PowerShell 中查看紧凑列表时可用以下命令。若只连接了 Vector，指定 `-Backend Vector` 可以避免尝试加载其他厂商的驱动。

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Vector |
    Format-Table PhysicalChannel, PhysicalDevice, DeviceLabel, ChannelLabel, Serial, ChannelId -AutoSize
```

Kvaser 需安装匹配位宽的 CANlib 驱动；`Backend` 填写 `Kvaser`，`Serial`、`DeviceLabel` 和 `ChannelLabel` 复制枚举结果。详见 [Kvaser 配置](../DL/Kvaser/README.md)。默认枚举列表保留原来的三个后端，Kvaser 通过 `-Backend Kvaser` 或多后端列表显式选择。

### 枚举结果和启动条件

在 PowerShell 窗口中可按需指定多个后端。重复的名称会自动去重。ControlCAN 仅查询指定类型及索引的板卡，读取板卡信息时可能短暂打开设备。

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak,Vector
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Kvaser
.\Application\UdsClient.ps1 -Mode Enumerate -Backend ControlCAN -ControlCanType 4 -ControlCanIndex 0
```

控制台和 Enumerate-*.log 在所有扫描完成后依次输出 [BACKEND SUMMARY]、[PHYSICAL DEVICE SUMMARY]、[PHYSICAL CHANNEL SUMMARY] 和 [SUMMARY]。PowerShell 成功输出流仅包含原始通道对象。指定 -CompareExample 时会额外启动独立示例进程，示例结果不计入统计。

| 状态 | 含义 |
|---|---|
| OK / FOUND / MATCHED | 后端返回通道、设备已识别、通道唯一匹配 |
| NO_CHANNELS | 后端调用成功，返回零个通道 |
| LOAD_FAILED / ENUMERATION_FAILED | 加载或接口检查失败、调用枚举失败。查看该后端的 Error |
| NOT_FOUND | 对照设备行检查序列号，对照通道行检查通道标签和设备标签 |
| AMBIGUOUS / DUPLICATE_PORT | 无法唯一定位，或多个配置占用同一端口 |
| NOT_SCANNED | 后端未纳入本次扫描，例如被 -Backend 排除 |
| UNVERIFIED | 没有配置序列号，也没有足够的通道匹配信息确认设备身份 |

例如序列号 100 对应 Vector_A，配置里只为 CAN 1 定义了别名。CAN 2 仍会显示 PhysicalDevice=Vector_A，PhysicalChannel 留空。若 Vector_A 根本未出现，会继续检查 Vector_B、Vector_C 和其他后端。Required=False 的备用设备缺失不会阻止启动。DetectedChannels 是扫描到的原始端口数，MatchedChannels 是已匹配的配置通道数。MissingChannels 只统计找不到的通道，UnresolvedChannels 还包含歧义、端口冲突和驱动失败。SkippedChannels 单独统计未扫描项。

- Enumerate 允许零通道和配置不匹配。后端加载或调用失败时，先输出完整汇总和成功通道，再抛出汇总异常，便于自动化调用识别失败。
- Validate 离线检查三份配置，不访问硬件。ControlCAN 可以作为备用设备保留，目前只支持枚举，不能作为诊断通道。
- Run 先检查配置，再按需加载后端。所有必需通道均匹配后才逐个打开。若预检失败，已匹配的通道也不会打开，报告的 Routes 和 Requests 为空。匹配只代表识别了端口，驱动仍可能在实际打开时报告占用等错误。

### 一台设备使用两个通道

若希望把 TBOX 改接序列号 100 的第二通道，可以将物理通道表内的 Vector2 替换为下面一项。Vector1 和 Vector2 将共同引用 Vector_A，其他配置不必改动。实际 DeviceLabel 和 ChannelLabel 请以本机枚举结果为准。该示例未应用到默认配置。

```json
{
    "Name": "Vector2",
    "PhysicalDevice": "Vector_A",
    "DeviceLabel": "",
    "ChannelLabel": "CAN 2",
    "Bitrate": 500000
}
```

Enumerate 与 JSON 报告的 Routes 都使用 `PhysicalChannel`、`PhysicalDevice`、`Backend`、`DeviceLabel`、`ChannelLabel`、`Serial`、`ChannelId`。前两个是本地别名，两个 Label 是驱动返回的字符串。Enumerate 额外输出 Condition，ChannelId 以十六进制显示。Routes 按 ECU 记录 Name、Tx、Rx 和 Functional，ChannelId 保持为数值。

## 每个 ECU 的参数如何生效

先从 `Defaults` 复制一份配置，再逐个应用 `Clients` 内的同名字段。每个客户端的配置独立。省略 Uds 或 Tp、写成空对象 `{}` 或者只填部分参数都可以。显式的 `0` 会覆盖默认值。启动时查看英文 `[CONFIG]` 和 `[TP]` 日志可确认合并结果。

| 字段 | 用途 |
|---|---|
| `Defaults.PduCapacity` | 默认 65536 字节。用于 TP 重组缓冲区、UDS 请求和响应长度上限、C# 接收缓冲区。VIN 模板至少需要 20 字节 |
| `Defaults.Uds` | UDS 时序、超时和自动保活策略。TimingMode 为 1 时，成功切换会话后，UDS 可以依据 0x50 更新 P2 和 P2Star |
| `Defaults.Tp` | TP 的八个时间参数和 BS、STmin、WftMax、Padding。STmin 为原始编码值，Padding 为十进制填充字节 |
| `Clients[].Uds.KeepAlive` | 每个控制器的独立设置，随工程提供的四项均显式填 0 |
| `Clients[].Uds.S3Client` | 保活调度间隔，单位毫秒。随库主配置为 2000，测试配置为 200。按本工程 UDS 约束须为正数，S3Server 非零时还须小于 S3Server |

### TesterPresent 选项

| KeepAlive | 生效条件和行为 |
|---|---|
| 0 | 关闭。只设置 S3Client 不会自动发帧 |
| 1 | 在非默认会话中，客户端空闲且达到发送时机后，通过物理请求 ID 发送 3E 80 |
| 2 | 在非默认会话中，通过 Functional ID 调度 3E 80。同一物理通道、同一功能地址的客户端共享端点。该帧可能被多个控制器接收 |

只希望某个控制器使用物理保活时，将该控制器的 `Uds.KeepAlive` 改为 1 即可。即使把 `Defaults.Uds.KeepAlive` 改成 1，显式设置为 0 的控制器仍然关闭。删除局部值就会继承默认值。两处都省略时回退至 0。使用 JSON 整数 0、1、2，布尔值和字符串不会被接受。

保活由 UDS 调度线程在 Host 运行期间发送。短流程可能在首次发送前退出。Requests 只记录脚本提交的事务，查看实际保活帧需使用 CAN Trace。保活发送成功无法证明 ECU 当前会话状态。

### 单个控制器覆盖示例

下面仅演示替换 Clients 中 ABS 这一项，未应用到随包配置。BCM 与 ABS 共用 Vector1，BCM 的参数仍保持原值。

```json
{
    "Name": "ABS",
    "PhysicalChannel": "Vector1",
    "Tx": "0x18DA0BF9",
    "Rx": "0x18DAF90B",
    "Functional": "0x18DBFFF9",
    "PduCapacity": 8192,
    "Uds": { "KeepAlive": 1, "S3Client": 200, "RequestTimeout": 10000 },
    "Tp": { "NCr": 1500, "BS": 4, "STmin": 10 }
}
```

### 迁移旧配置

早于 Validate 版本且仍在使用下表旧字段的配置需要迁移，字段值、设备序列号和通道别名可以保留。使用 `-ConfigDir` 时，也需同步更新该目录。旧字段会触发英文提示。

| 文件 | 原字段 | 新字段 |
|---|---|---|
| `physical_devices.json` | Name、Backend、Serial | 保持原样 |
| `physical_channels.json` | Device | DeviceLabel |
| `physical_channels.json` | Channel | ChannelLabel |
| `ecus.json` | Clients[].Bus | Clients[].PhysicalChannel |

每条物理通道记录保留 Name、PhysicalDevice 和 Bitrate。DeviceLabel 可留空，ChannelLabel 必填。相同设备标签、通道标签出现在多台设备上时，应在设备表中指定各自的 Serial。对更早的合并配置，先将 Backend 和 Serial 移到设备表，再用 PhysicalDevice 引用对应的设备名。

更早版本的 ecus.json 若尚未使用 Defaults，还需执行以下迁移。

- 将原来根级的 Uds 和 Tp 移入 Defaults。Clients 保留在根级。
- 将原 Flow 里的 BS、STmin、WftMax 和 Padding 移入同级 Tp，将 Capacity 改名为 PduCapacity 并放在与 Tp 同级的位置。各 ECU 的旧覆盖项同样处理。

## 代码入口与接口变更

| 文件 | 主要职责 |
|---|---|
| UdsClient.ps1 | 解析启动参数、选择运行模式、启动与清理 |
| scripts/ChannelEnumeration.ps1 | Get-PhysicalChannel 独立枚举并输出跟踪日志 |
| scripts/ChannelMatching.ps1 | 统一匹配设备和通道，检测端口冲突并输出汇总 |
| scripts/ConfigurationValidation.ps1 | Test-DiagnosticConfiguration 汇总配置问题，Assert-DiagnosticConfiguration 输出结果并阻止带错启动 |
| scripts/DiagnosticRegistration.ps1 | Register-CanBackend 去重注册，随后由 Register-PhysicalChannel 打开通道，Register-EcuClient 注册 ECU 并记录路由 |
| scripts/UdsDiagnostics.ps1 | New-EcuConfig 将已校验的参数转换为 C# 对象，Invoke-UdsBatch 先批量提交再收集结果 |
| scripts/WorkflowManager.ps1 | 解析指定流程声明，检查依赖和容量，选出本次运行所需资源并调用流程 |
| workflows/TemplateWorkflow.ps1 | 可复制的流程模板，演示单个或多个 ECU 读取 VIN |
| DiagnosticHost.cs | 加载 DLL、检查 ABI、管理原生对象和回调 |
| debug/DebugChannelEnumeration.ps1 | 编译 C# 调试符号，等待附加调试器后执行 Enumerate |

C# 的 `DiagnosticHost.AddBackend(string backendName, string modulePath)` 接收后端名称和 DLL 路径。自定义脚本调用 `Register-CanBackend` 时依次传入主机、拓扑、工程根目录、构建配置和可选的错误字典。

## 定位启动问题

1. 在 `scripts/ChannelMatching.ps1` 的 `Resolve-ChannelTopology` 查看 $Scans、$channelRows 和 $deviceRows。随后在 `scripts/DiagnosticRegistration.ps1` 的 `Register-PhysicalChannel` 检查 `$physicalDevice.Name`、`$physicalDevice.Serial` 和 `$physicalChannel.ChannelInfo.Id`。确认每个别名对应的实际端口。
2. 在 `Register-EcuClient` 查看每个 ECU 对应的通道名和 Tx、Rx。仅注册本次选中的 ECU。
3. 在主脚本的 `$diagnosticHost.Start()` 停下。进入 C# 的 `PhysicalChannel.Start()`，在 `setCallbacks`、`startChannel` 和 `startUdsManager` 三次调用后分别查看 `resultCode`。
4. 失败时对照控制台的 `[ERROR]` 和 JSON 的 Error。可在 `UDS/uds/uds.c` 的 `uds_manager_start` 查看 count、sealed、stopping 和 worker。调试暂停会影响协议计时。

单独调试枚举可运行 `Application/debug/DebugChannelEnumeration.ps1`，在 Visual Studio 中附加到脚本输出的 x86 进程，选择托管和本机调试。依次检查 `EnumeratePhysicalChannels`、`CanBackend.ReadChannelSnapshot` 和 `DL_EnumerateChannels`。枚举不执行诊断请求。外部工具和操作系统自身的报错语言由其运行环境决定。

## 回归测试

下面的命令从工程根目录运行，每项测试在独立的 PowerShell 进程中执行。应用层测试不加载厂商驱动，不打开 CAN 通道。

```powershell
Get-ChildItem .\Application\tests\Test*.ps1 | ForEach-Object {
    & "$PSHOME\powershell.exe" -NoProfile -File $_.FullName
    if ($LASTEXITCODE -ne 0) { throw $_.Name }
}
```

使用 Windows PowerShell 5.1 时可直接执行以上命令。使用 PowerShell 7 时将进程名改为 `pwsh`。也可使用原工程的 CMake 集成测试配置。

```powershell
cmake -S . -B build/check -G "Visual Studio 17 2022" -A Win32 -DBUILD_INTEGRATION_TESTS=ON
ctest --test-dir build/check -C Release -R "^(application_|workflow_)" --output-on-failure
```

| 测试 | 覆盖范围 |
|---|---|
| application_validate | 配置错误汇总、地址冲突、启动拦截 |
| application_json_profiles | JSON 数组、单条记录、嵌套结构 |
| application_channel_selection | 端口筛选、序列号、别名冲突、C# 接口签名 |
| application_enumeration_preflight | 加载失败、缺少设备、重复端口、多匹配时禁止打开通道 |
| application_profile | 参数继承、单独覆盖、保活策略 |
| application_topology | 通道和设备引用、重复名称、标签和波特率 |
| application_workflow_manager | 三种模式、固定和动态目标、容量、流程调度、通用 DID 回显 |
| workflow_template | 单目标、多目标、响应长度、响应头及 VIN 字符 |
