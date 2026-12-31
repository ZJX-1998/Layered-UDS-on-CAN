# Kvaser Data Link (CANlib)

Kvaser uses the unchanged DL ABI v2 (`Data_Link.h`, 17 exported functions). The adapter only handles CAN traffic and device lifecycle. ISO-TP and UDS remain independent DLLs.

## Files

| File | Responsibility |
|---|---|
| `source/DL_Kvaser.c` | Channel enumeration, bit timing, lifecycle, CAN frames and native status |
| `source/kvaser_api.h/.c` | CANlib function table and secure runtime loading |
| `lib_Device/` | Existing Kvaser SDK headers; unchanged |
| `CMakeLists.txt` | Independent `DL_Kvaser.dll` target |

## Windows build

Install the official [Kvaser CANlib driver](https://kvaser.com/download/) for the device. Both Win32 and x64 use the filename `canlib32.dll`; the binary architecture must match the caller. The uploaded SDK contains headers and no CANlib runtime. CMake builds the adapter without the vendor import library; at runtime the DLL is loaded from the adapter directory or the secure Windows default DLL search directories.

Run from the project root.

```powershell
cmake --preset x86
cmake --build --preset x86-debug --target DL_Kvaser
cmake --build --preset x86-release --target DL_Kvaser
```

Output: `DL/export/x86/Debug/DL_Kvaser.dll` or `DL/export/x86/Release/DL_Kvaser.dll`. To build the complete diagnostic stack, omit `--target DL_Kvaser`. Use the corresponding x64 presets for native x64 hosts. `DL_BUILD_KVASER=OFF` disables this backend if desired.

## Connect from PowerShell

Use a fresh **32-bit Windows PowerShell** session, and confirm `[IntPtr]::Size` is 4.

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Kvaser -Configuration Debug |
    Format-Table Backend, DeviceLabel, ChannelLabel, Serial, ChannelId, Condition -AutoSize
```

The enumeration records use the native product description, hardware serial number (blank if unavailable), and `CAN n` where n is the device-local number returned by CANlib. `ChannelId` is the CANlib global channel index plus one because DL reserves zero. Copy the labels and serial from the actual enumeration, including the native port number. Re-enumerate after hot-plugging hardware; the global channel index may change.

CANlib also reports virtual CAN ports if installed. Their serial numbers may be absent. Select a physical device and port explicitly for bench use.

Add or update a record in each local profile. The values shown below are placeholders; retain other devices, ECUs and actual timing/address parameters.

`Application/config/physical_devices.json`

```json
{
    "Name": "Kvaser_A",
    "Backend": "Kvaser",
    "Serial": "COPY_SERIAL_FROM_ENUMERATE"
}
```

`Application/config/physical_channels.json`

```json
{
    "Name": "Kvaser1",
    "PhysicalDevice": "Kvaser_A",
    "DeviceLabel": "COPY_DEVICE_LABEL_FROM_ENUMERATE",
    "ChannelLabel": "COPY_CHANNEL_LABEL_FROM_ENUMERATE",
    "Bitrate": 500000
}
```

In the desired ECU record in `ecus.json`, set `"PhysicalChannel": "Kvaser1"`. Match the bitrate and IDs to the authorized bench; these examples do not supply vehicle-specific IDs.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM -Configuration Debug
```

The existing application uses Classic CAN. Native DL callers can select ISO CAN FD or non-ISO CAN FD on devices that advertise the respective capability.

## Lifecycle and confirmation

| DL operation | CANlib implementation |
|---|---|
| Enumerate | `canGetNumberOfChannels`, `canGetChannelData` |
| Open / Init | Save the channel index; open exclusively with initialization access, configure the desired timing and verify readback |
| Start / Stop | `canBusOn` / `canBusOff` |
| Write | `canWrite`, converting DL DLC codes to payload byte lengths |
| TX confirmation | `canRead` with `canMSG_TXACK`; `canWrite` success only means queued |
| Receive / wait | `canRead`, driver-owned event and common worker wake event |
| Close / Shutdown | `canClose` / `canUnloadLibrary` after all handles close |

The common DL layer serializes operations on the same CANlib handle. The driver event is only waited on and is not reset or closed by the application. TX requests and TX acknowledgements from other handles do not indicate received frames. Queue overrun, bus-off, TX failure and unmatched or missing ACKs are handled by the existing common fault/confirmation logic.

The adapter requires genuine native TX acknowledgement for active use. It does not report a successful transmission based on the native queue acceptance alone. CAN FD mode and listen-only require the relevant per-channel capability. Some devices have different timing limits; initialization fails if CANlib rejects the timing or its readback does not match the requested bitrate and sample point (within the common ±1 percentage point tolerance). The implementation is tested with a mock driver, and real device timing and event behavior require Windows bench verification.

## Tests

```powershell
cmake --preset x86-tests
cmake --build --preset x86-tests-debug
ctest --preset x86-tests-debug -R "Kvaser|kvaser" --output-on-failure
```

These tests use a mock CANlib driver and a real ISO-TP library. They cover lifecycle, identity, multiple channels, TX confirmation, invalid frames, bus-off, overruns, Classic CAN and CAN FD. The exports test checks the 17 functions in the production DLL without requiring hardware.
