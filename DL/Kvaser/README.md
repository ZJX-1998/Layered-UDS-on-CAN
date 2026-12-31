# Kvaser CANlib backend

[Data link guide](../README.md) · [Profile setup](../../Application/README.md#configure-a-route) · [Test matrix](../../TESTING.md)

The Kvaser adapter implements DL ABI 2. [DL_Kvaser.c](source/DL_Kvaser.c) handles enumeration, timing, channel state and frames. [kvaser_api.c](source/kvaser_api.c) resolves CANlib functions at runtime. The shared DL layer coordinates worker callbacks and pending confirmations.

## Build and load

Install the [Kvaser CANlib driver](https://kvaser.com/download/) for the interface. Both 32-bit and 64-bit Windows use the file name `canlib32.dll`. The binary must match the calling process. The bundled headers allow compilation without a CANlib import library. The driver and runtime must still be installed for hardware access.

From the project root, build just the adapter for enumeration.

```powershell
cmake --preset x86
cmake --build --preset x86-debug --target DL_Kvaser
```

For a diagnostic run, also build the rest of the stack with `cmake --build --preset x86-debug`. Use `-Configuration Debug` with these binaries.

## Match the correct connector

In a new x86 Windows PowerShell session, request Kvaser explicitly.

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Kvaser -Configuration Debug -NoFileLog |
    Format-Table Backend,DeviceLabel,ChannelLabel,Serial,ChannelId,Condition -AutoSize
```

| Report field   | Interpretation                                                  |
| -------------- | --------------------------------------------------------------- |
| `DeviceLabel`  | Native product description                                      |
| `Serial`       | Hardware serial as text. It can be blank for virtual devices    |
| `ChannelLabel` | `CAN n` with the device-local number from CANlib, possibly zero |
| `ChannelId`    | Global CANlib channel index plus one. DL reserves zero          |

Use the labels returned for the actual connector. Global indices may change after hot-plugging. Re-enumerate and verify that virtual channels cannot match the intended physical port.

### Example profile entries

Insert the following records into the corresponding arrays in a private copy of the profiles. Replace the placeholders with enumeration output. Verify the bitrate on the bench.

**physical_devices.json**

```json
{
    "Name": "Kvaser_A",
    "Backend": "Kvaser",
    "Serial": "COPY_SERIAL_FROM_ENUMERATE"
}
```

**physical_channels.json**

```json
{
    "Name": "Kvaser1",
    "PhysicalDevice": "Kvaser_A",
    "DeviceLabel": "COPY_DEVICE_LABEL_FROM_ENUMERATE",
    "ChannelLabel": "COPY_CHANNEL_LABEL_FROM_ENUMERATE",
    "Bitrate": 500000
}
```

In `ecus.json` set the chosen client's `PhysicalChannel` to `Kvaser1`. Validate that profile directory with the [application guide](../../Application/README.md). The PowerShell host uses Classic CAN. Native clients can request FD modes supported by the selected device.

## Runtime behavior

| Operation           | CANlib behavior                                                                              |
| ------------------- | -------------------------------------------------------------------------------------------- |
| Enumerate           | Read channel count and per-channel metadata                                                  |
| Open and initialize | Reserve the index, obtain exclusive initialization access, program timing and check readback |
| Start and stop      | `canBusOn` and `canBusOff`                                                                   |
| Write               | `canWrite` queues the frame. DL converts DLC to payload bytes                                |
| Confirm             | `canRead` returns the local `canMSG_TXACK` event                                             |
| Receive             | Wait on the driver event and common wake event. Keep TX acknowledgements out of the RX path  |
| Release             | `canClose` for each handle and `canUnloadLibrary` after all handles close                    |

Only the driver owns its event. Do not reset or close it from caller code. Initialization can fail when the driver rejects timing or readback differs from the requested settings. Check capabilities, access rights and competing tools before changing the profile.

## Verify without hardware

```powershell
cmake --preset x86-tests
cmake --build --preset x86-tests-debug
ctest --preset x86-tests-debug -R "Kvaser|kvaser" --output-on-failure
```

The mock tests cover discovery, lifecycle, timing, acknowledgement and error paths. Confirm real driver timing, device identity and bus behavior separately on the target system.
