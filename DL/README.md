# CAN data link

[Project](../README.md) · [Public header](export/Data_Link.h) · [ISO-TP](../TP/README.md) · [Kvaser](Kvaser/README.md) · [Tests](../TESTING.md)

The data link (DL) maps an ISO-TP link to a CAN port. Each backend exposes the same 17 entry points through ABI version 2. The common layer handles routing, lifecycle, timestamping, worker coordination and confirmation. Vendor adapters translate device-specific operations.

## Select a backend

| Backend    | Runtime             | ISO CAN FD   | Non-ISO CAN FD | TX completion source                        |
| ---------- | ------------------- | ------------ | -------------- | ------------------------------------------- |
| Peak       | `PCANBasic.dll`     | If supported | No             | PCAN echo                                   |
| Vector     | `vxlapi.dll` on x86 | If supported | If supported   | Classic TX completion or FD TX OK event     |
| ControlCAN | `ControlCAN.dll`    | No           | No             | Legacy driver return count, explicit opt-in |
| Kvaser     | `canlib32.dll`      | If supported | If supported   | CANlib TX acknowledgement                   |

All four native adapters expose Classic CAN functionality. Test the actual port capabilities returned by enumeration. Backend flags describe the maximum feature set. The supplied PowerShell application uses Classic CAN and permits ControlCAN **only for enumeration**.

- **Peak** — Read the device label and the full port label from the enumerator. A friendly name such as `CAN 1` may differ from the PCAN label. Verified transmission requires a matching echo.
- **Vector** — Match the serial and device-local port. Inspect the XL driver channel configuration if the port is missing, in use or has no initialization access.
- **ControlCAN** — Supply a board type and index. A probe may temporarily open the device to read board information. An absent board can produce a backend error. The legacy API does not provide an independent transmit completion event.
- **Kvaser** — Use the [CANlib setup guide](Kvaser/README.md). Device-local numbering may begin at zero.

## Build and discover ports

From the repository root in a Visual Studio 2022 environment, use the following presets.

```powershell
cmake --preset x86
cmake --build --preset x86-release
```

The host looks for `DL/export/x86/Release/DL_<Backend>.dll`. Install drivers and vendor runtimes matching the process architecture. The CMake switches `DL_BUILD_PEAK`, `DL_BUILD_VECTOR`, `DL_BUILD_CONTROLCAN` and `DL_BUILD_KVASER` select backends. `DL_STAGE_VENDOR_DLLS` defaults to off. Check redistribution rights and architecture before staging vendor files.

In a 32-bit Windows PowerShell session, select an installed backend.

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak -NoFileLog
.\Application\UdsClient.ps1 -Mode Enumerate -Backend ControlCAN -ControlCanType 4 -ControlCanIndex 0 -NoFileLog
```

The [standalone enumerator](examples/dl_example.c) accepts an absolute adapter DLL path and, for manual enumeration, the board type and index. Build examples using the test presets in [Testing](../TESTING.md). In PowerShell, `-CompareExample` requests the separate comparison when that executable is available.

## Native lifecycle

```mermaid
flowchart TD
    A["Open and initialize"] --> B["Bind callbacks and links"]
    B --> C["Start worker"]
    C --> D["Send and receive frames"]
    D --> E["Stop and drain"]
    E --> F{"Worker and callbacks stopped?"}
    F -->|Yes| G["Close the channel"]
    F -->|No| H["Retain handles and callback storage"]
    H --> E
```

Use [Data_Link.h](export/Data_Link.h) for exact calling conventions, structure sizes and return types. Check every status before the next transition. The current per-library limits are 32 physical channels and 1024 link bindings.

| Phase           | Entry points                                                                 | Caller responsibility                                                                              |
| --------------- | ---------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------- |
| Inspect         | `DL_GetAbiInfo`, `DL_GetCapabilities`                                        | Check ABI, structure sizes and discovery mode                                                      |
| Discover        | `DL_EnumerateChannels`                                                       | Pass a selector when required. Query count, allocate records and choose a unique available channel |
| Reserve         | `DL_OpenChannel`                                                             | Use the opaque ID from this scan. Retain any handle returned on partial failure for cleanup        |
| Configure       | `DL_InitDefaults`, `DL_InitChannel`                                          | Select bus mode, bit timing, listen mode and confirmation policy before starting                   |
| Wire            | `DL_SetCallbacks`, `DL_BindLink`                                             | Register the TP manager and bind each logical link to one physical channel                         |
| Activate        | `DL_StartChannel`                                                            | Start the backend and worker only after registration                                               |
| Exchange        | `DL_L_Data_request`                                                          | Preserve the link and submission token until the corresponding confirmation                        |
| Inspect runtime | `DL_GetTimeUs`, `DL_GetStatistics`, `DL_GetChannelStatus`, `DL_GetErrorText` | Compare timestamps in one monotonic epoch. Interpret native status within the selected vendor      |
| Release         | `DL_StopChannel`, `DL_CloseChannel`, `DL_Shutdown`                           | Stop outside callbacks, wait for quiescence, close handles and release global resources            |

Use `DL_EnumerateChannels(selector, NULL, 0, &count, &status)` for sizing. The device set can change between calls. Handle `DL_BUFFER_TOO_SMALL` and repeat discovery when needed. Store profile selectors instead of persisting a transient channel ID.

### Channel settings

`DL_InitDefaults` initializes Classic CAN at 500,000 bit/s and a nominal sample point of 875 per mille. FD data defaults are 2,000,000 bit/s and 800 per mille. Confirmation timeout defaults to 1000 ms. These are library initializers. The actual bus and driver determine which values are appropriate.

The host requires compatible TP frame layouts even on a Classic CAN bus. Use the integrated FD-capable TP ABI. For native FD traffic, distinguish DLC codes from byte lengths. The adapter translates to the representation required by the vendor.

### Confirmation and receive paths

1. TP submits a frame with a token. A successful enqueue can precede physical transmission.
2. The worker correlates a vendor confirmation to the pending frame. It reports completion using the original token and routes incoming data to TP.
3. TP starts the next applicable timer or reports a completed PDU to UDS. A confirmed CAN frame alone says nothing about UDS acceptance.

`DL_TX_CONFIRM_VERIFIED` is the default. In an independent native application the legacy ControlCAN backend requires an explicit choice of `DL_TX_CONFIRM_DRIVER_REPORTED` for ordinary active transmission. A driver count offers weaker evidence than a hardware event. Changing this native setting does not enable ControlCAN Run mode in the supplied application.

### Failure handling

| Observation                 | Action                                                                                 |
| --------------------------- | -------------------------------------------------------------------------------------- |
| No matching port            | Compare native labels, serial, driver installation and board selector                  |
| `DL_BUSY` or `DL_NOT_READY` | Check lifecycle and pending work. Preserve accepted request ownership                  |
| `DL_NOT_SUPPORTED`          | Check per-port capabilities, requested timing, bus mode and TX policy                  |
| Missing or mismatched echo  | Check acknowledgement support and deadlines. Inspect the channel fault before retrying |
| Bus status unknown          | The worker may have no observation yet. Verify the controller and wiring separately    |
| Worker stop timed out       | Keep callback targets and the DLL alive until termination is established               |

On backend initialization failure, close any retained handle according to the header contract. Never unload a module while another thread can still call it.

## Add a backend

Use [Common/dl_backend.h](Common/dl_backend.h) as the private interface and [Kvaser](Kvaser/README.md) as a working example. Keep native types inside the adapter. Implement discovery, timing, device ownership, receive and confirmation. Advertise only supported capabilities. Add a CMake target, a mock driver and lifecycle tests. For application integration, update the PowerShell backend selection and validation rules separately.

See [DL tests](tests/CMakeLists.txt) and the [cross-layer test guide](../TESTING.md) for mock, export and TP integration coverage.
