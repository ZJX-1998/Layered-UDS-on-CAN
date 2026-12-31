# BCM 五阶段刷写操作说明

适用版本为 GitHub `main` 提交 `485e8c9e3137fddeb4cf512177d3d1873825b64e` 的增量更新。建议先在授权的独立台架上验证。功能寻址会影响同一网络中接收该地址的其他 ECU，尤其是通信控制和 DTC 设置。运行前核对稳定供电、总线隔离、固件来源、硬件匹配、编程条件以及失败恢复方案。

本次进度条增量包基于已支持 `-ShowTransferData` 和 `-NoFileLog` 的 BCM 刷写工程。只需合并覆盖同名文件，无需重编译 DLL。下面的编译步骤用于首次安装完整 BCM 刷写功能。

## 1. 安装与编译

从工程根目录解压并替换同名文件，保留现有 JSON、其他工作流和本地刷写资源。请勿删除原目录。使用 Visual Studio 2022 和 CMake 在根目录执行以下命令。

```powershell
cmake --preset x86
cmake --build --preset x86-release
```

本次新增 UDS 功能请求标志，必须更新 `UDS/export/x86/Release/UDS.dll`。TP 和 DL 的接口不变。需要调试时使用 `x86-debug` 及 `-Configuration Debug`。更换 C# 文件后重开 Windows PowerShell x86，避免复用旧类型。运行前检查 `[IntPtr]::Size` 为 4。

## 2. 本地资源和配置

按照 [packages/BCM/README.md](packages/BCM/README.md) 放入 RAM 驱动、APP 和 x86 算法 DLL。包内不提供真实固件或算法。默认以 `Application` 为资源路径起点，和启动目录及 `-ConfigDir` 无关。

- 在 `config/ecus.json` 配置 BCM 的 `PhysicalChannel`、`Tx`、`Rx`、`Functional` 及定时。还需核对设备及物理通道配置。仓库中的地址是示例值。
- 工作流固定 BCM，请省略 `-Ecu`。最低 PDU 容量为 4095。仅刷写快照启用 `KeepAlive=2`，使用配置的 `S3Client`，不会改写 JSON。
- [BcmFlashWorkflow.ps1](workflows/BcmFlashWorkflow.ps1) 顶部的 `FlashPackage` 可更改文件名。文件名只允许英文、数字、点、下划线和连字符，不接受路径。文件名首字符必须是字母、数字或下划线。
- `DriverRanges` 和 `ApplicationRanges` 是允许范围，`ProtectedRanges` 是禁写范围。使用十六进制闭区间字符串数组，格式为 `@('0xSTART-0xEND', ...)`。每个连续段须完整落入一个允许区间。只要与保护区相交就停止。
- `EraseUnit` 为固定扇区大小，单位为字节。大于 0 时要求 APP 起始地址和长度均对齐。工具不自动向外扩大擦除范围。若目标是非均匀扇区，单一粒度无法验证全部边界，请逐段与厂家扇区表核对。
- 阶段 1 读取硬件版本 F191 和软件版本 F189，阶段 5 再读 F189。只要收到与请求对应的 `62 F1 91` 或 `62 F1 89`，就继续执行。版本内容仅作显示和记录，不比较目标版本。超时、否定响应、服务号或 DID 不匹配仍会报错。
- 可打印 ASCII 去掉末尾的空格和零字节后显示。全零、全空格和二进制内容按原始十六进制显示。只有肯定响应头时显示 `<no data>`。
- 默认允许范围与保护区为空，`EraseUnit=0`。缺少内存限制会提示警告。运行前请核对固件与硬件是否匹配，并在隔离台架上确认内存区间。

## 3. 离线校验

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash
```

Validate 检查配置、工作流元数据、固件内容和 DLL 的 PE32/x86 标识及导出名称。它编译托管辅助类型，不加载供应商 DLL，不发送诊断请求。缺失文件会合并报错。检查每行 `[PLAN]` 的起止地址及长度，APP 和 RAM Driver 的地址不能相交。

- S-Record 支持 S1、S2、S3 数据，S0 头、S5/S6 计数及对应的 S9/S8/S7 结束记录。扩展名包括 s19、s28、s37、srec、mot。单文件使用统一数据地址宽度。安装 SREC-3 后，S3 数据也可使用校验正确、无附加数据的 S9 结束记录，解析器会提示核对固件。
- Intel HEX 支持 00 至 05 记录，扩展名 hex、ihex。拒绝跨 64 KiB 页的单条数据记录。
- 两者均校验记录长度、行校验和、结束记录、重叠及 32 位溢出。按地址排序，相邻记录合并，空洞不填充。入口地址不作为下载地址。
- 返回的 `FirmwareImage` 含 FileName、FileFormat、FilePath、TotalSize、SegmentCount、StartAddress、EndAddress 及 Segments。每段含 Index、Address、Length 和 Data。TotalSize 不计空洞，EndAddress 为最后一个实际数据字节的地址。
- PE 头和导出名无法证明 DLL 的调用约定、依赖项或算法与 ECU 标定匹配。请使用已验证的供应商文件。

## 4. 运行

**以下命令会关闭普通通信和 DTC 记录，执行擦写、复位并清除 DTC。** 运行前保存原有故障信息，确保具备恢复条件。特别注意，按指定流程，F002 的最终否定响应只产生警告，因此必须在流程外确认车辆状态、供电和厂家编程前提。

```powershell
.\Application\UdsClient.ps1 -Mode Run -Workflow BcmFlash -Configuration Release
```

Run 会先重复离线检查，使用本次解析的镜像。启动前加载指定 x86 DLL 并解析函数入口。正常阶段分界如下。

| 阶段 | 诊断动作 |
| --- | --- |
| 1 编程前准备 | 功能 10 83，物理 31 01 F0 02，功能 85 82、28 83 01，物理读取 F191、F189 |
| 2 编程准备 | 10 02，安全访问级别 3，写入固定 F184 指纹 |
| 3 下载驱动 | 每段执行 34、36、37。整个驱动下载后执行 31 01 F0 01 与 31 01 FF 01 |
| 4 APP 编程 | 对所有 APP 段分别执行 FF00 并检查结果。全部擦除完成后才下载各段，执行两项检查，暂停保活，11 01，等待 1000 ms，功能 10 83 |
| 5 恢复 | 功能 28 80 01、85 81、10 81，停止保活，14 FF FF FF 清除 DTC，读回 F189 |

驱动和 APP 的完整性检查都严格发送四个字节 `31 01 F0 01`。例程要求匹配的 `71 01 RID_H RID_L 00`。仅 F002 的最终否定响应允许继续，非零肯定结果、报文错误、超时和 TP 失败均终止。NRC 78 由 UDS 层等待最终结果。

下载地址和长度各 4 字节，大端序。每个区段单独解析 74 长度字段。块数据上限取 ECU 返回的完整块长、PDU 容量和 4095 三者最小值，再扣除 SID 和块序号两个字节。每段从 01 开始，FF 后回到 00。每个 76 必须回显块号。控制台显示动态进度、速率和剩余时间。

## 5. 安全访问与日志

`SecurityAlgorithm.cs` 使用 Windows x86 cdecl 调用供应商的 `GenerateKeyEx`。第 2 个参数为 UInt16，级别为 UInt32，第 4 个参数是 ANSI ECU 名称 BCM。输出缓冲区为 32 字节，实际长度使用第 7 个引用参数。接受返回值 0 且长度 1 至 32 的结果。返回值 1 至 4 分别表示缓冲区不足、级别错误、变体错误和未指定错误。全零 Seed 按 ECU 已解锁处理。

### 5.1 下载进度

`FlashTransfer.ps1` 在每段 `74` 响应通过检查后、发送第一块 `36` 之前显示进度。进度条从 `74` 下一行开始，使用回车符在控制台末行刷新。每段传输只保留一条最终进度，不需要定位到上一行。进度按整份镜像累计，只有收到块序号匹配的 `76` 才增加已传字节数。RAM 驱动和 APP 分别计数。

- 每 200 ms 最多进行一次常规刷新。段开始、段结束和传输失败时立即刷新。绿色表示正常传输，失败时红色显示最后已确认的进度。窄窗口会缩短进度条并省略部分统计值。
- 每段最后的进度保留在 `37` 请求之前。若镜像有多个区段，中间段的进度可以低于 100%。进度达到 100% 仅表示数据块已全部确认，仍需检查 `77` 及后续校验结果。
- 开启 `-ShowTransferData` 时，每次打印 TX 或 RX 前先擦掉末行进度，允许长报文按窗口宽度自然换行，再在报文下方恢复进度条。新报文不会夹入进度文本，旧报文也不会被进度条覆盖。
- 程序检测到标准输出重定向时，只为每段写入一次结束或失败进度，保留应显示的诊断报文。进度行不写入 JSON。若终端或采集工具将回车符转换为换行，请在交互式 PowerShell 控制台直接运行。
- 传输失败时保留请求和实际收到的响应。超时没有响应时不会生成虚假的 RX。检查错误中的地址和块序号即可定位失败块。

### 5.2 屏幕输出和文件日志

默认隐藏 RAM Driver 和 APP 正常传输的 `36` 请求和匹配的 `76` 响应。进度条、传输速率、预计剩余时间、阶段提示和其他服务的输出保持不变。需要逐块查看时加上 `-ShowTransferData`。

| Run 参数 | 正常 36 / 76 | 传输异常 | 进度条 | JSON 报告 |
| --- | --- | --- | --- | --- |
| 默认 | 隐藏 | 显示 | 保留 | 完整 |
| `-ShowTransferData` | 显示 | 显示 | 保留 | 完整 |
| `-NoFileLog` | 隐藏 | 显示 | 保留 | 关闭 |
| `-ShowTransferData -NoFileLog` | 显示 | 显示 | 保留 | 关闭 |

`27` 的 Seed 和 Key 继续随普通 TX/RX 显示。下面节选自启用 `-ShowTransferData` 后的测试输出。

```text
[TX] BCM Physical 27 03
[RX] BCM 67 03 CE AB
[TX] BCM Physical 27 04 55 AA
[RX] BCM 67 04
[TX] BCM Physical 36 01 01 02 03
[RX] BCM 76 01
```

**以下命令会实际刷写 BCM。** 如需离线检查，请使用第 3 节的 `Validate` 命令。

```powershell
.\Application\UdsClient.ps1 -Mode Run -Workflow BcmFlash -Configuration Debug -ShowTransferData
```

### 5.3 报告内容

- 默认将报告保存到 `Application/logs`。无论是否显示正常传输，`Requests` 都保留完整的 `RequestHex`、`ResponseHex`、请求字节数 `RequestLength` 和响应字节数组 `Response`。无响应时 `ResponseHex` 为空。底层分帧、自动保活和中间等待帧请用 CAN Trace 查看。
- `-NoFileLog` 优先于 `-LogDir`。无论是否发生错误，均不创建日志目录、JSON 文件或输出 `[REPORT]` 路径。
- **请妥善保管报告和终端记录。** 文件日志包含 Seed、Key 和固件数据。即使关闭文件日志，终端仍可能显示安全访问报文和失败块的完整内容。外部录屏、转录和重定向由终端环境控制。

## 6. 出错与恢复

- 保活按 S3Client 调度，实际功能发送受共享端点和 P3Func 保护间隔约束。抑制肯定响应的会话切换仅提供本地保活提示，无响应不能证明切换完成。
- 擦除前或复位已确认后出错，工作流按已执行的步骤尝试恢复通信和 DTC。超时导致客户端失同步时，恢复请求可能失败，请核对实际状态。
- 从提交第一条擦除请求到复位确认之间发生错误，停止后续刷写，不自动复位、不清 DTC。保持供电，记录最后成功的段、地址、块号与 NRC，按厂家的 Bootloader 恢复流程处理。
- 复位后固定等待 1000 ms。若 BCM 启动较慢，需按其规范调整。抑制响应的恢复指令需要在台架上确认实际通信与 DTC 状态。不要仅凭控制台完成标记判断版本匹配或整车已恢复。
