// DiagnosticHost.cs  |  Multi-ECU diagnostic host and physical CAN channel enumeration
// Discovery   UdsClient.ps1 -> EnumeratePhysicalChannels -> CanBackend.ReadChannelSnapshot -> DL_EnumerateChannels
// Setup       DiagnosticHost -> AddBackend -> EnumerateChannels -> AddPhysicalChannel -> AddEcuClient -> Start
// Requests    EcuClient.SubmitRequest -> UDS worker -> EcuClient.WaitForResult
// Shutdown    Dispose -> CanBackend.Close -> PhysicalChannel.Close
// Debugging   Locate breakpoints by method name and load the PDB that matches this source file.
using System;
using System.IO;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

// DiagnosticHost owns the modules and objects for one diagnostic run. EnumeratePhysicalChannels runs without a host instance.
public sealed class DiagnosticHost : IDisposable
{

// 1. Load native modules and resolve exported functions

    /************************************************************************************************
    * Function    : LoadLibraryW
    * Description : Load a DLL using the Windows Unicode loader.
    * Parameters  :
    *   [I] path
    *       Absolute path to the DLL.
    * Return      : Module handle or zero on failure. Read the last Win32 error immediately.
    ************************************************************************************************/
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    private static extern IntPtr LoadLibraryW(string path);

    /************************************************************************************************
    * Function    : GetProcAddress
    * Description : Resolve an exported function by its exact name.
    * Parameters  :
    *   [I] module
    *       Loaded DLL handle.
    *   [I] name
    *       Case-sensitive export name.
    * Return      : Function address or zero on failure.
    ************************************************************************************************/
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi, ExactSpelling = true, SetLastError = true)]
    private static extern IntPtr GetProcAddress(IntPtr module, string name);

    /************************************************************************************************
    * Function    : FreeLibrary
    * Description : Release one Windows module reference.
    * Parameters  :
    *   [I] module
    *       Loaded DLL handle.
    * Return      : True on success or false on failure.
    ************************************************************************************************/
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FreeLibrary(IntPtr module);

    // 2. Native data structures
    // Keep field order and widths consistent with uds.h, can_iso_tp.h and Data_Link.h.
    // Timing mirrors uds_timing_t. Durations use milliseconds. MaxPending is a count and the last two fields select modes.
    // P2 and P6 limit the time to response start and completion, respectively. The Star variants apply after NRC 0x78.
    // P3Phys and P3Func govern request spacing. S3Client sets the keep-alive period. S3Server is the ECU session timeout.
    // Delta fields provide margins for server-derived timing. TxTimeout covers transmission, RequestTimeout the entire transaction.
    // MaxPending=0 allows any number of pending replies within the time limit. TimingMode=1 uses timing from valid 0x50 replies.
    // ResponseMode=0 uses the start of a response. Mode 1 waits for the complete PDU.
    [StructLayout(LayoutKind.Sequential)]
    public struct Timing
    {
        public uint P2, P2Star, P6, P6Star, P3Phys, P3Func, S3Client, S3Server, DeltaP2, DeltaP2Star, DeltaP6,
            DeltaP6Star, TxTimeout, RequestTimeout, MaxPending, TimingMode, ResponseMode;
    }
    // TpTiming mirrors tp_timing_config_t. Each field is an unsigned 16-bit duration in milliseconds.
    // NAs and NAr cover data and FC transmit confirmations. NBs waits for a peer FC. NBr limits local FC preparation.
    // NCs limits the time to submit the next consecutive frame (CF). NCr limits the wait for an incoming CF.
    // SubmitTimeout=0 inherits the applicable N_A timer. FunctionalNAs=0 inherits NAs.
    [StructLayout(LayoutKind.Sequential)]
    public struct TpTiming
    {
        public ushort NAs, NAr, NBs, NBr, NCs, NCr, SubmitTimeout, FunctionalNAs;
    }
    // Each DLL reports its ABI below. Pointer is the pointer width in bytes. Manager and Link are structure sizes.
    [StructLayout(LayoutKind.Sequential)]
    struct UdsAbi
    {
        public uint Version, Pointer, Manager, Transport, Timing, Client, Options, Result, Status, MaxClients,
            MaxFunctional;
    }
    // The caller supplies TP storage. Each Align field gives the required alignment in bytes.
    [StructLayout(LayoutKind.Sequential)]
    struct TpAbi
    {
        public uint Version, Major, Minor, Patch, Pointer, Frame, Manager, ManagerAlign, Link, LinkAlign,
            Physical, PhysicalAlign, ChannelConfig, ManagerConfig, MaxChannels, MaxEvents, MaxPending,
            SupportsFD;
    }
    // DL_AbiInfo contains 13 uint32_t fields. Enumerate checks record sizes. Diagnostic setup also checks configuration and callbacks.
    [StructLayout(LayoutKind.Sequential)]
    struct DlAbi
    {
        public uint Version, Pointer, TpAbi, Frame, ChannelInfo, ChannelConfig, Callbacks, Statistics,
            MaxChannels, MaxLinks, Capabilities, Selector, Status;
    }
    // The UDS adapter uses these ISO_TP.dll entry points to submit, abort and schedule TP work.
    [StructLayout(LayoutKind.Sequential)]
    struct Api
    {
        public IntPtr Abi, Request, AbortTx, AbortRx, Process, Deadline;
    }
    // Transport exposes the adapter to UDS. Pass this Context to the functions in the same table.
    [StructLayout(LayoutKind.Sequential)]
    struct Transport
    {
        public IntPtr Context, Request, Cancel, Process, Deadline;
    }
    // UDS manager settings. Clock supplies monotonic time. Retry is the delay in ms before retrying a busy submission.
    [StructLayout(LayoutKind.Sequential)]
    struct UdsManager
    {
        public IntPtr Clock, Context;
        public Transport Transport;
        public uint Retry;
    }
    // Physical and Functional identify adapter endpoints. Address holds the CAN IDs. TxMax and RxMax are byte limits.
    [StructLayout(LayoutKind.Sequential)]
    struct UdsClient
    {
        public Timing Timing;
        public ulong Physical, Functional;
        public uint KeepAlive, TxMax, RxMax;
    }
    // Per-request options. Echo counts bytes to match after the SID. Timeout=0 inherits the client timeout.
    [StructLayout(LayoutKind.Sequential)]
    struct Options
    {
        public uint Flags, Echo, Timeout;
    }
    // Status is the UDS outcome, TransportStatus is the lower-layer result when available, and Nrc is the ECU rejection code.
    // Length counts final PDU bytes. Pending counts matching 0x78 replies. Transaction identifies the request. ElapsedUs uses microseconds.
    [StructLayout(LayoutKind.Sequential)]
    public struct Result
    {
        public int Status, TransportStatus;
        public uint Length, Pending, Nrc, Reserved;
        public ulong Transaction, ElapsedUs;
    }
    // The CAN ID has three separate flags. Preserve the reserved byte to maintain the native layout.
    [StructLayout(LayoutKind.Sequential)]
    struct CanId
    {
        public uint Id;
        public byte Extended, Fd, Remote, Reserved;
    }
    // Tx and Rx identify the physical request and response. Functional is the functional request ID. Mode selects the link type.
    [StructLayout(LayoutKind.Sequential)]
    struct Address
    {
        public CanId Tx, Rx, Functional;
        public uint Mode;
    }
    // TP notifies UDS of reception, transmit confirmation and first-frame arrival. Unused callbacks retain their defaults.
    [StructLayout(LayoutKind.Sequential)]
    struct Callbacks
    {
        public IntPtr Indication, Confirm, FF, Debug, Ready, Error;
    }
    // Receiver flow control. WaitInterval uses ms. WftMax limits consecutive local FC.WAIT frames. Zero disables WAIT.
    // BS=0 allows an unlimited block. STmin is the encoded separation time. Dlc is the maximum transmit DLC.
    [StructLayout(LayoutKind.Sequential)]
    struct Flow
    {
        public ushort WaitInterval;
        public byte WftMax, BS, STmin, Dlc;
    }
    // Receive checks and transmit padding have separate policies. TxMode controls padding and TxByte supplies the fill value.
    [StructLayout(LayoutKind.Sequential)]
    struct Padding
    {
        public uint RxMode, RxFC, RxContent, TxMode;
        public byte TxByte, RxByte;
    }
    // Per-link TP settings. PhysicalChannel owns the physical receive buffer. Capacity counts bytes.
    [StructLayout(LayoutKind.Sequential)]
    struct TpChannel
    {
        public IntPtr Context;
        public Address Address;
        public Callbacks Callbacks;
        public TpTiming Timing;
        public Flow Flow;
        public Padding Padding;
        public IntPtr RxBuffer;
        public uint Capacity;
    }
    // Retry uses microseconds. Burst limits priority bursts. Dispatch=1 runs state machines only in manager_process.
    [StructLayout(LayoutKind.Sequential)]
    struct Scheduler
    {
        public uint Retry;
        public ushort Burst;
        public uint Dispatch;
    }
    // TP sends frames through Request and calls Wake to notify the UDS worker when events arrive.
    [StructLayout(LayoutKind.Sequential)]
    struct TpManager
    {
        public IntPtr Context, Clock, Request, Wake;
        public Scheduler Scheduler;
    }
    // DL_ChannelConfig uses bit/s for bitrates, parts per thousand for sample points and ms for ConfirmTimeout.
    // ConfirmMode=0 requires independent transmission confirmation. Mode 1 accepts the driver's reported result.
    [StructLayout(LayoutKind.Sequential)]
    struct DlConfig
    {
        public uint Mode, ArbitrationBitrate, DataBitrate;
        public ushort ArbitrationSample, DataSample;
        public byte Brs, Listen, ConfirmMode, Reserved;
        public uint ConfirmTimeout;
    }
    // DL passes Manager to the TP receive and confirmation callbacks. Stop callbacks before unloading the modules.
    [StructLayout(LayoutKind.Sequential)]
    struct DlCallbacks
    {
        public IntPtr Manager, Indication, Confirm;
    }
    // DL_ChannelInfo holds one physical channel. Pass the opaque 64-bit Id unchanged to DL_OpenChannel.
    // Capabilities is a bitmask. Condition values are 0 for available, 1 for occupied and 2 for unknown.
    // These strings are inline char arrays. Serial may be empty because Peak's configurable device_id is not a serial number.
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Ansi)]
    public struct DlChannel
    {
        public ulong Id;
        public uint Capabilities, Condition;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]
        public string DeviceLabel;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string ChannelLabel;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string Serial;
    }

    // 3. Delegate signatures for native exports
    // GetExportDelegate<T> wraps an export address in a delegate. Match the C parameter order, field widths and x86 StdCall convention.
    // IntPtr holds pointers or handles. UIntPtr represents size_t. The DLL writes results to out parameters.

    /************************************************************************************************
    * Function    : GetUdsLayout
    * Description : Query the UDS field offsets and sizes for one native structure.
    * Parameters  :
    *   [I] type
    *       Native layout selector.
    *   [O] layout
    *       Caller-allocated layout record.
    *   [I] size
    *       Available bytes in the layout buffer.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetUdsLayout(uint type, IntPtr layout, uint size);

    /************************************************************************************************
    * Function    : GetTpLayout
    * Description : Query the TP field offsets and sizes for one native structure.
    * Parameters  :
    *   [I] type
    *       Native layout selector.
    *   [O] layout
    *       Caller-allocated layout record.
    *   [I] size
    *       Available bytes in the layout buffer.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetTpLayout(uint type, IntPtr layout, UIntPtr size);

    /************************************************************************************************
    * Function    : GetUdsAbi
    * Description : Query the UDS ABI version and native structure sizes.
    * Parameters  :
    *   [O] abiInfo
    *       Native metadata written by the module.
    *   [I] size
    *       Capacity of abiInfo in bytes.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetUdsAbi(out UdsAbi abiInfo, uint size);

    /************************************************************************************************
    * Function    : GetTpAbi
    * Description : Query the TP ABI version and native structure sizes.
    * Parameters  :
    *   [O] abiInfo
    *       Native metadata written by the module.
    *   [I] size
    *       Capacity of abiInfo in bytes.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetTpAbi(out TpAbi abiInfo, UIntPtr size);

    /************************************************************************************************
    * Function    : GetDlAbi
    * Description : Query the DL ABI version and native structure sizes.
    * Parameters  :
    *   [O] abiInfo
    *       Native metadata written by the module.
    *   [I] size
    *       Capacity of abiInfo in bytes.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetDlAbi(out DlAbi abiInfo, UIntPtr size);
    // Connect UDS to TP by creating the adapter, retrieving its transport, attaching managers and binding endpoints.

    /************************************************************************************************
    * Function    : CreateAdapter
    * Description : Create an adapter from the ISO-TP entry points.
    * Parameters  :
    *   [I] api
    *       Function pointers retained by the adapter.
    *   [O] adapter
    *       New adapter handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateAdapter(ref Api api, out IntPtr adapter);

    /************************************************************************************************
    * Function    : AdapterTransport
    * Description : Retrieve the transport used by the UDS manager.
    * Parameters  :
    *   [I] adapter
    *       Adapter handle.
    *   [O] transport
    *       Callback table and context.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int AdapterTransport(IntPtr adapter, out Transport transport);

    /************************************************************************************************
    * Function    : Attach
    * Description : Associate both managers with an adapter.
    * Parameters  :
    *   [I] adapter
    *       Transport adapter.
    *   [I] udsManager
    *       Native UDS scheduler.
    *   [I] tpManager
    *       Native ISO-TP scheduler.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int Attach(IntPtr adapter, IntPtr udsManager, IntPtr tpManager);

    /************************************************************************************************
    * Function    : Bind
    * Description : Bind a UDS endpoint to a TP link.
    * Parameters  :
    *   [I] adapter
    *       Adapter handle.
    *   [I] endpoint
    *       Logical endpoint number.
    *   [I] link
    *       Native TP link handle.
    *   [I] addressing
    *       Zero for physical or one for functional addressing.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int Bind(IntPtr adapter, ulong endpoint, IntPtr link, byte addressing);
    // Apply project settings after loading native defaults. Each create call has a corresponding destroy operation.

    /************************************************************************************************
    * Function    : DefaultUdsManager
    * Description : Load native UDS manager defaults.
    * Parameters  :
    *   [O] config
    *       Destination configuration structure.
    * Return      : void
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void DefaultUdsManager(out UdsManager config);

    /************************************************************************************************
    * Function    : DefaultUdsClient
    * Description : Load native UDS client defaults.
    * Parameters  :
    *   [O] config
    *       Destination configuration structure.
    * Return      : void
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void DefaultUdsClient(out UdsClient config);

    /************************************************************************************************
    * Function    : CreateUdsManager
    * Description : Create a UDS scheduler for one physical channel.
    * Parameters  :
    *   [I] config
    *       Manager timing, clock and transport.
    *   [O] manager
    *       Created UDS manager handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateUdsManager(ref UdsManager config, out IntPtr manager);

    /************************************************************************************************
    * Function    : CreateUdsClient
    * Description : Register an ECU client with a UDS manager.
    * Parameters  :
    *   [I] manager
    *       Owning UDS manager.
    *   [I] config
    *       Endpoints, timing and PDU limits.
    *   [O] clientHandle
    *       Created client handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateUdsClient(IntPtr manager, ref UdsClient config, out IntPtr clientHandle);
    // C# allocates TP manager, link and physical storage. Each size argument gives the usable length in bytes.

    /************************************************************************************************
    * Function    : CreateTpManager
    * Description : Initialize a TP manager in caller-owned memory.
    * Parameters  :
    *   [I/O] storage
    *       Aligned storage retained until shutdown.
    *   [I] size
    *       Usable storage bytes.
    *   [I] config
    *       Clock, callbacks and scheduling policy.
    *   [O] manager
    *       Initialized TP manager handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int CreateTpManager(IntPtr storage, UIntPtr size, ref TpManager config, out IntPtr manager);

    /************************************************************************************************
    * Function    : DefaultTpChannel
    * Description : Load native ISO-TP channel defaults.
    * Parameters  :
    *   [O] config
    *       Destination configuration structure.
    * Return      : void
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void DefaultTpChannel(out TpChannel config);

    /************************************************************************************************
    * Function    : AddTpChannel
    * Description : Create a TP link in caller-owned storage.
    * Parameters  :
    *   [I] manager
    *       Owning TP manager.
    *   [I] endpointId
    *       Unique local endpoint number.
    *   [I/O] link
    *       Aligned link storage.
    *   [I] linkSize
    *       Available link bytes.
    *   [I/O] physical
    *       Physical state storage or zero for functional links.
    *   [I] physicalSize
    *       Available physical state bytes.
    *   [I] config
    *       Address, timing and flow control configuration.
    *   [O] linkHandle
    *       Created TP link handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int AddTpChannel(IntPtr manager, ushort endpointId, IntPtr link, UIntPtr linkSize, IntPtr physical,
                              UIntPtr physicalSize, ref TpChannel config, out IntPtr linkHandle);

    /************************************************************************************************
    * Function    : Enumerate
    * Description : Query the channel count or populate a caller-supplied array.
    * Parameters  :
    *   [I] selector
    *       Native selector or zero for automatic enumeration.
    *   [O] channels
    *       Output buffer or zero for a count query.
    *   [I] capacity
    *       Maximum number of records in channels.
    *   [O] count
    *       Required or actual number of records.
    *   [O] driverStatus
    *       Backend-specific status when available.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int Enumerate(IntPtr selector, IntPtr channels, uint capacity, out uint count,
                           out uint driverStatus);
    // Open a channel by its enumerated Id. Use the returned handle to initialize, bind, start and close it.

    /************************************************************************************************
    * Function    : OpenDl
    * Description : Open an enumerated DL channel.
    * Parameters  :
    *   [I] channelId
    *       Native channel identifier.
    *   [O] handle
    *       Open DL channel handle.
    *   [O] driverStatus
    *       Backend-specific status when available.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int OpenDl(ulong channelId, out IntPtr handle, out uint driverStatus);

    /************************************************************************************************
    * Function    : DefaultDl
    * Description : Read DL channel defaults.
    * Parameters  :
    *   [O] config
    *       Destination for the native defaults.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int DefaultDl(out DlConfig config);

    /************************************************************************************************
    * Function    : InitDl
    * Description : Configure an open channel.
    * Parameters  :
    *   [I] handle
    *       Open DL channel.
    *   [I] config
    *       Bitrate, mode and confirmation policy.
    *   [O] driverStatus
    *       Backend-specific status when available.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int InitDl(IntPtr handle, ref DlConfig config, out uint driverStatus);

    /************************************************************************************************
    * Function    : SetDlCallbacks
    * Description : Register the TP receive and confirmation hooks.
    * Parameters  :
    *   [I] handle
    *       DL channel handle.
    *   [I] callbacks
    *       Manager context and native function pointers.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int SetDlCallbacks(IntPtr handle, ref DlCallbacks callbacks);
    // Several exports share these signatures. Check the export name at each call site for parameter semantics.

    /************************************************************************************************
    * Function    : TwoHandles
    * Description : Associate a DL channel with a TP link.
    * Parameters  :
    *   [I] channel
    *       DL channel handle.
    *   [I] link
    *       TP link handle.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int TwoHandles(IntPtr channel, IntPtr link);

    /************************************************************************************************
    * Function    : OneHandle
    * Description : Call a lifecycle or processing operation on one native object.
    * Parameters  :
    *   [I] handle
    *       Object expected by the bound export.
    * Return      : Status defined by the bound export.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int OneHandle(IntPtr handle);

    /************************************************************************************************
    * Function    : HandleUInt
    * Description : Wait for a UDS client or stop a DL worker.
    * Parameters  :
    *   [I] handle
    *       Client or channel handle.
    *   [I] timeoutMs
    *       Maximum blocking time in milliseconds.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int HandleUInt(IntPtr handle, uint timeoutMs);

    /************************************************************************************************
    * Function    : StopTp
    * Description : Request TP shutdown.
    * Parameters  :
    *   [I] manager
    *       TP manager handle.
    *   [I] mode
    *       Native shutdown mode.
    *   [I] timeoutMs
    *       Shutdown budget in milliseconds.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int StopTp(IntPtr manager, uint mode, uint timeoutMs);

    /************************************************************************************************
    * Function    : StateTp
    * Description : Query the TP scheduler state.
    * Parameters  :
    *   [I] manager
    *       TP manager handle.
    *   [O] state
    *       Current lifecycle state.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int StateTp(IntPtr manager, out uint state);

    /************************************************************************************************
    * Function    : NoArgs
    * Description : Call DL_Shutdown.
    * Parameters  : None
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int NoArgs();

    // Submit returns a transaction ID. Collect writes the final PDU to the caller's buffer and fills Result.

    /************************************************************************************************
    * Function    : Submit
    * Description : Submit one asynchronous diagnostic transaction.
    * Parameters  :
    *   [I] client
    *       Native ECU client.
    *   [I] requestPdu
    *       Complete UDS payload.
    *   [I] length
    *       Payload length in bytes.
    *   [I] options
    *       Echo check and timeout overrides.
    *   [O] transaction
    *       Accepted transaction ID.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int Submit(IntPtr client, [In] byte[] requestPdu, uint length, ref Options options,
                        out ulong transaction);

    /************************************************************************************************
    * Function    : Collect
    * Description : Collect the final UDS result.
    * Parameters  :
    *   [I] client
    *       Native ECU client.
    *   [O] response
    *       Destination PDU buffer.
    *   [I] capacity
    *       Available response bytes.
    *   [O] result
    *       Status, length, timing and transaction metadata.
    * Return      : Final UDS status or a collection error.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int Collect(IntPtr client, [Out] byte[] response, uint capacity, out Result result);

    /************************************************************************************************
    * Function    : ErrorString
    * Description : Translate a native UDS result.
    * Parameters  :
    *   [I] resultCode
    *       Signed UDS status.
    * Return      : Borrowed pointer to the native status text.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate IntPtr ErrorString(int resultCode);

    // 4. Host state, ABI checks and resource ownership
    // All physical channels share udsModule and tpModule. Each backend owns its DL module. Client names must be unique within the host.
    IntPtr udsModule, tpModule;
    TpAbi tpAbiInfo;
    bool started, disposed;
    readonly List<CanBackend> backends = new List<CanBackend>();
    readonly Dictionary<string, EcuClient> clients =
        new Dictionary<string, EcuClient>(StringComparer.OrdinalIgnoreCase);

    /************************************************************************************************
    * Function    : GetSizeUInt32
    * Description : Get the size of a marshalled structure for a uint32_t argument.
    * Parameters  :
    *   [I] type
    *       Managed structure type.
    * Return      : Native size in bytes as UInt32.
    ************************************************************************************************/
    static uint GetSizeUInt32(Type type)
    {
        return (uint)Marshal.SizeOf(type);
    }

    /************************************************************************************************
    * Function    : GetSizeUIntPtr
    * Description : Get the size of a marshalled structure for a size_t argument.
    * Parameters  :
    *   [I] type
    *       Managed structure type.
    * Return      : Native size in bytes as UIntPtr.
    ************************************************************************************************/
    static UIntPtr GetSizeUIntPtr(Type type)
    {
        return new UIntPtr(GetSizeUInt32(type));
    }

    /************************************************************************************************
    * Function    : ThrowIfFailed
    * Description : ThrowIfFailed the result of a native operation that returns zero on success.
    * Parameters  :
    *   [I] resultCode
    *       Signed native status code.
    *   [I] operation
    *       Operation name and diagnostic context.
    * Return      : void
    * Exceptions  : A nonzero code raises InvalidOperationException with decimal and hexadecimal
    *               values.
    * Notes       : Collect final ECU responses separately so negative responses remain valid
    *               results.
    ************************************************************************************************/
    static void ThrowIfFailed(int resultCode, string operation)
    {
        if (resultCode != 0)
            throw new InvalidOperationException(operation + " failed: " + resultCode + " (0x" +
                                                resultCode.ToString("X") + ")");
    }

    /************************************************************************************************
    * Function    : LoadNativeModule
    * Description : Load a native library by absolute path.
    * Parameters  :
    *   [I] path
    *       Relative or absolute module path.
    * Return      : Loaded module handle owned by the caller.
    * Exceptions  : An invalid path or a loader failure prevents initialization.
    ************************************************************************************************/
    static IntPtr LoadNativeModule(string path)
    {
        IntPtr module = LoadLibraryW(Path.GetFullPath(path));
        if (module == IntPtr.Zero)
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), path);
        return module;
    }

    /************************************************************************************************
    * Function    : GetExportAddress
    * Description : Resolve one entry point in a loaded library.
    * Parameters  :
    *   [I] module
    *       Native module handle.
    *   [I] exportName
    *       Exact symbol name in the export table.
    * Return      : Unmanaged function address.
    * Exceptions  : Missing exports raise EntryPointNotFoundException.
    ************************************************************************************************/
    static IntPtr GetExportAddress(IntPtr module, string exportName)
    {
        IntPtr address = GetProcAddress(module, exportName);
        if (address == IntPtr.Zero)
            throw new EntryPointNotFoundException(exportName);
        return address;
    }

    /************************************************************************************************
    * Function    : GetExportDelegate<T>
    * Description : Bind an exported function to a managed delegate of type T.
    * Parameters  :
    *   [I] module
    *       Native module handle.
    *   [I] exportName
    *       Exact native export name.
    * Return      : Delegate of type T, valid while the module is loaded.
    * Exceptions  : The symbol cannot be resolved or T is not a compatible delegate type.
    * Notes       : T must match the native signature, calling convention and argument widths.
    ************************************************************************************************/
    static T GetExportDelegate<T>(IntPtr module, string exportName)
        where T : class
    {
        return (T)(object)Marshal.GetDelegateForFunctionPointer(GetExportAddress(module, exportName),
                                                                typeof(T));
    }

    /************************************************************************************************
    * Function    : CreateCanId
    * Description : Create a classical CAN identifier. Values above 0x7FF select an extended frame.
    * Parameters  :
    *   [I] id
    *       Unsigned CAN identifier, up to 29 bits.
    * Return      : CanId with the appropriate frame format.
    * Exceptions  : An identifier above 0x1FFFFFFF is invalid.
    ************************************************************************************************/
    static CanId CreateCanId(uint id)
    {
        if (id > 0x1fffffff)
            throw new ArgumentOutOfRangeException("id");
        return new CanId { Id = id, Extended = (byte)(id > 0x7ff ? 1 : 0) };
    }

    /************************************************************************************************
    * Function    : ValidateAbiLayout
    * Description : Compare size, field count, offsets and field widths against the native ABI.
    * Parameters  :
    *   [I] structureType
    *       Managed structure in declaration order.
    *   [I] layoutKind
    *       Structure selector defined by the corresponding native header.
    *   [I] isTpLayout
    *       True for ISO-TP, false for UDS.
    * Return      : void
    * Exceptions  : A failed layout query or mismatched field prevents startup.
    ************************************************************************************************/
    void ValidateAbiLayout(Type structureType, uint layoutKind, bool isTpLayout)
    {
        // Three 32-bit header fields precede fixed-length arrays of 32-bit field offsets and sizes.
        uint maxFields = isTpLayout ? 48u : 24u;
        uint layoutBytes = (3u + 2u * maxFields) * 4u;
        IntPtr layoutBuffer = Marshal.AllocHGlobal((int)layoutBytes);
        try
        {
            if (isTpLayout)
                ThrowIfFailed(GetExportDelegate<GetTpLayout>(tpModule, "can_iso_tp_get_abi_layout")(
                                  layoutKind, layoutBuffer, new UIntPtr(layoutBytes)),
                              "TP layout");
            else
                ThrowIfFailed(GetExportDelegate<GetUdsLayout>(udsModule, "uds_get_abi_layout")(
                                  layoutKind, layoutBuffer, layoutBytes),
                              "UDS layout");
            // Check declaration order too. Two structures of equal size can have different field offsets.
            var fields = structureType.GetFields();
            Array.Sort(fields, (a, b) => a.MetadataToken.CompareTo(b.MetadataToken));
            if (Marshal.ReadInt32(layoutBuffer) != Marshal.SizeOf(structureType) ||
                Marshal.ReadInt32(layoutBuffer, 8) != fields.Length)
                throw new InvalidOperationException("ABI layout mismatch: " + structureType.Name);
            for (int i = 0; i < fields.Length; i++)
            {
                if (Marshal.ReadInt32(layoutBuffer, 12 + i * 4) !=
                        Marshal.OffsetOf(structureType, fields[i].Name).ToInt32() ||
                    Marshal.ReadInt32(layoutBuffer, 12 + (int)maxFields * 4 + i * 4) !=
                        Marshal.SizeOf(fields[i].FieldType))
                    throw new InvalidOperationException("ABI member mismatch: " + structureType.Name + "." +
                                                        fields[i].Name);
            }
        }
        finally
        {
            Marshal.FreeHGlobal(layoutBuffer);
        }
    }

    /************************************************************************************************
    * Function    : DiagnosticHost
    * Description : Load UDS and ISO-TP, validate the ABI and retain both modules for the run.
    * Parameters  :
    *   [I] udsPath
    *       Path to the UDS library.
    *   [I] tpPath
    *       Path to the ISO-TP library.
    * Return      : Constructor. Initializes this DiagnosticHost.
    * Exceptions  : A load failure, incompatible version or incompatible structure layout stops
    *               setup.
    ************************************************************************************************/
    public DiagnosticHost(string udsPath, string tpPath)
    {
        try
        {
            udsModule = LoadNativeModule(udsPath);
            tpModule = LoadNativeModule(tpPath);
            UdsAbi udsAbiInfo;
            ThrowIfFailed(GetExportDelegate<GetUdsAbi>(udsModule, "uds_get_abi_info")(
                              out udsAbiInfo, GetSizeUInt32(typeof(UdsAbi))),
                          "UDS ABI");
            ThrowIfFailed(GetExportDelegate<GetTpAbi>(tpModule, "can_iso_tp_get_abi_info")(
                              out tpAbiInfo, GetSizeUIntPtr(typeof(TpAbi))),
                          "TP ABI");
            // Check versions, pointer width and key structure sizes before checking individual fields against the header layout IDs.
            if (udsAbiInfo.Version != 1 || udsAbiInfo.Pointer != IntPtr.Size ||
                udsAbiInfo.Client != GetSizeUInt32(typeof(UdsClient)) ||
                udsAbiInfo.Timing != GetSizeUInt32(typeof(Timing)) ||
                udsAbiInfo.Manager != GetSizeUInt32(typeof(UdsManager)) ||
                udsAbiInfo.Transport != GetSizeUInt32(typeof(Transport)) ||
                udsAbiInfo.Options != GetSizeUInt32(typeof(Options)) ||
                udsAbiInfo.Result != GetSizeUInt32(typeof(Result)) || tpAbiInfo.Version != 10 ||
                tpAbiInfo.Major != 9 || tpAbiInfo.Minor != 1 || tpAbiInfo.Pointer != IntPtr.Size ||
                tpAbiInfo.Frame != 76 || tpAbiInfo.ChannelConfig != GetSizeUInt32(typeof(TpChannel)) ||
                tpAbiInfo.ManagerConfig != GetSizeUInt32(typeof(TpManager)))
                throw new InvalidOperationException("Incompatible UDS/TP ABI or process bitness");
            ValidateAbiLayout(typeof(UdsManager), 0, false);
            ValidateAbiLayout(typeof(Transport), 1, false);
            ValidateAbiLayout(typeof(Timing), 2, false);
            ValidateAbiLayout(typeof(UdsClient), 3, false);
            ValidateAbiLayout(typeof(Options), 4, false);
            ValidateAbiLayout(typeof(Result), 5, false);
            ValidateAbiLayout(typeof(CanId), 0, true);
            ValidateAbiLayout(typeof(Address), 2, true);
            ValidateAbiLayout(typeof(Callbacks), 3, true);
            ValidateAbiLayout(typeof(TpTiming), 4, true);
            ValidateAbiLayout(typeof(Flow), 5, true);
            ValidateAbiLayout(typeof(Padding), 6, true);
            ValidateAbiLayout(typeof(TpChannel), 7, true);
            ValidateAbiLayout(typeof(Scheduler), 8, true);
            ValidateAbiLayout(typeof(TpManager), 9, true);
        }
        catch
        {
            Dispose();
            throw;
        }
    }

    /************************************************************************************************
    * Function    : ValidateHostState
    * Description : Enforce the host lifecycle before registration or request handling.
    * Parameters  :
    *   [I] requireStarted
    *       True for a running host, false for registration before startup.
    * Return      : void
    * Exceptions  : The host has been disposed or is in the wrong state.
    ************************************************************************************************/
    void ValidateHostState(bool requireStarted)
    {
        if (disposed || started != requireStarted)
            throw new InvalidOperationException("Invalid diagnostic host state");
    }

    /************************************************************************************************
    * Function    : AddBackend
    * Description : Register a single backend module before adding physical channels.
    * Parameters  :
    *   [I] backendName
    *       Unique backend name such as Vector or Peak.
    *   [I] modulePath
    *       Path to the DL library.
    * Return      : CanBackend representing the registered backend.
    * Exceptions  : Duplicate registration or an incompatible module stops setup.
    ************************************************************************************************/
    public CanBackend AddBackend(string backendName, string modulePath)
    {
        ValidateHostState(false);
        foreach (CanBackend other in backends)
            if (String.Equals(other.Name, backendName, StringComparison.OrdinalIgnoreCase) ||
                String.Equals(other.PathName, Path.GetFullPath(modulePath), StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("Duplicate driver module: " + backendName);
        CanBackend backend = new CanBackend(this, backendName, modulePath);
        backends.Add(backend);
        return backend;
    }

    /************************************************************************************************
    * Function    : Start
    * Description : Start all registered physical channels after client registration.
    * Parameters  : None
    * Return      : void
    * Exceptions  : The host has no clients, its state is invalid or a physical channel fails to start.
    * Notes       : Dispose the host even after partial startup. The failing native call identifies
    *               its physical channel.
    ************************************************************************************************/
    public void Start()
    {
        ValidateHostState(false);
        if (clients.Count == 0)
            throw new InvalidOperationException("No ECUs registered");
        foreach (CanBackend backend in backends)
        {
            foreach (PhysicalChannel physicalChannel in backend.PhysicalChannels)
            {
                physicalChannel.Start();
            }
        }
        started = true;
    }

    /************************************************************************************************
    * Function    : GetEcuClient
    * Description : Find a registered client on a running host.
    * Parameters  :
    *   [I] ecuName
    *       Case-insensitive ECU name.
    * Return      : EcuClient for this ECU.
    * Exceptions  : The host is not running or the requested ECU is unknown.
    ************************************************************************************************/
    public EcuClient GetEcuClient(string ecuName)
    {
        ValidateHostState(true);
        return clients[ecuName];
    }

    /************************************************************************************************
    * Function    : Dispose
    * Description : Close backends in reverse order, then unload the shared TP and UDS libraries.
    * Parameters  : None
    * Return      : void
    * Exceptions  : AggregateException retains all shutdown errors. Modules are retained if cleanup
    *               is incomplete.
    ************************************************************************************************/
    public void Dispose()
    {
        if (disposed)
            return;
        disposed = true;
        List<Exception> errors = new List<Exception>();
        for (int i = backends.Count - 1; i >= 0; --i)
            backends[i].Close(errors);
        if (errors.Count != 0)
            throw new AggregateException("Incomplete shutdown. Native modules retained.", errors);
        if (tpModule != IntPtr.Zero)
            FreeLibrary(tpModule);
        if (udsModule != IntPtr.Zero)
            FreeLibrary(udsModule);
    }

    // 5. CanBackend owns a DL backend. Call DL_Shutdown once after all selected ports on this module have closed.
    public sealed class CanBackend
    {
        internal readonly DiagnosticHost Owner;
        internal readonly IntPtr Module;
        internal readonly string PathName;
        internal readonly List<PhysicalChannel> PhysicalChannels = new List<PhysicalChannel>();
        public readonly string Name;
        // A new host owns a new snapshot. Never reuse hardware state between runs.
        private DlChannel[] channelSnapshot;

        /************************************************************************************************
        * Function    : CanBackend
        * Description : Load a DL backend and verify its ABI before accessing channels.
        * Parameters  :
        *   [I] owner
        *       Host responsible for the module lifetime.
        *   [I] backendName
        *       Canonical Backend field from physical_devices.json.
        *   [I] modulePath
        *       Path to the backend library.
        * Return      : Constructor. Initializes this CanBackend.
        * Exceptions  : The module cannot load or the DL ABI is incompatible.
        ************************************************************************************************/
        internal CanBackend(DiagnosticHost owner, string backendName, string modulePath)
        {
            Owner = owner;
            Name = backendName;
            PathName = Path.GetFullPath(modulePath);
            Module = LoadNativeModule(modulePath);
            try
            {
                DlAbi dlAbiInfo;
                ThrowIfFailed(GetExportDelegate<GetDlAbi>(Module, "DL_GetAbiInfo")(
                                  out dlAbiInfo, GetSizeUIntPtr(typeof(DlAbi))),
                              "DL ABI");
                if (dlAbiInfo.Version != 2 || dlAbiInfo.Pointer != IntPtr.Size || dlAbiInfo.TpAbi != 10 ||
                    dlAbiInfo.Frame != 76 || dlAbiInfo.ChannelInfo != GetSizeUInt32(typeof(DlChannel)) ||
                    dlAbiInfo.ChannelConfig != GetSizeUInt32(typeof(DlConfig)) ||
                    dlAbiInfo.Callbacks != GetSizeUInt32(typeof(DlCallbacks)))
                    throw new InvalidOperationException("Incompatible DL ABI: " + Name);
            }
            catch
            {
                FreeLibrary(Module);
                throw;
            }
        }

        /************************************************************************************************
        * Function    : EnumerateChannels
        * Description : Capture the backend once per host and return a copy for preflight checks.
        * Parameters  : None
        * Return      : DlChannel array, empty when no channels are available.
        * Exceptions  : The host state is invalid or enumeration fails.
        ************************************************************************************************/
        public DlChannel[] EnumerateChannels()
        {
            Owner.ValidateHostState(false);
            if (channelSnapshot == null)
                channelSnapshot = ReadChannelSnapshot(Module, Name, IntPtr.Zero, null);
            return (DlChannel[])channelSnapshot.Clone();
        }

        /************************************************************************************************
        * Function    : ReadChannelSnapshot
        * Description : Query the channel count, allocate a buffer and copy the returned native
        *               records.
        * Parameters  :
        *   [I] module
        *       Loaded DL library handle.
        *   [I] backendName
        *       Backend name for errors.
        *   [I] selector
        *       Native selector pointer or zero for automatic enumeration.
        *   [I] log
        *       Optional synchronous trace callback for Enumerate mode.
        * Return      : DlChannel array in the order reported by the backend.
        * Exceptions  : The DL call fails, the count is invalid or the number of records exceeds
        *               capacity.
        ************************************************************************************************/
        internal static DlChannel[] ReadChannelSnapshot(IntPtr module, string backendName, IntPtr selector,
                                                        Action<string> log)
        {
            uint count, driverStatus;
            // DL_EnumerateChannels in DL/Common/dl_core.c dispatches through dl_backend.enumerate to the vendor adapter.
            Enumerate enumerateChannels = GetExportDelegate<Enumerate>(module, "DL_EnumerateChannels");
            if (log != null)
                log("DL_EnumerateChannels #1  capacity=0");
            // Pass 1 queries the count only. Break on the next statement after enumerateChannels returns to inspect resultCode, driverStatus and count.
            int resultCode = enumerateChannels(selector, IntPtr.Zero, 0, out count, out driverStatus);
            if (log != null)
                log(String.Format("  #1 rc={0} driver=0x{1:X8} count={2}", resultCode, driverStatus, count));
            // Enumerate requires rc=0. The diagnostic path also accepts DL_BUFFER_TOO_SMALL (6) on the count query.
            if (resultCode != 0 && (log != null || resultCode != 6))
                ThrowIfFailed(resultCode, backendName + " enumerate, driver=" + driverStatus);
            if (count == 0)
                return new DlChannel[0];
            // Enumerate rejects excessive counts before allocating memory. Capacity is measured in records.
            if (log != null && count > 4096)
                throw new InvalidOperationException("Invalid DL channel count: " + count);
            int recordSize = Marshal.SizeOf(typeof(DlChannel));
            uint capacity = count;
            // Allocate contiguous records. The checked expression catches conversion and multiplication overflow.
            IntPtr channelBuffer = Marshal.AllocHGlobal(checked(recordSize * (int)capacity));
            try
            {
                if (log != null)
                    log("DL_EnumerateChannels #2  capacity=" + capacity);
                // Pass 2 reads the records and updates count. Compare the returned count with capacity on the next line.
                resultCode = enumerateChannels(selector, channelBuffer, capacity, out count, out driverStatus);
                if (log != null)
                    log(String.Format("  #2 rc={0} driver=0x{1:X8} count={2}", resultCode, driverStatus,
                                      count));
                ThrowIfFailed(resultCode, backendName + " enumerate, driver=" + driverStatus);
                if (count > capacity)
                    throw new InvalidOperationException("Channel list changed");
                DlChannel[] result = new DlChannel[count];
                // Advance by the native record size. PtrToStructure copies inline strings before the native array is freed.
                for (int i = 0; i < count; ++i)
                    result[i] = (DlChannel)Marshal.PtrToStructure(IntPtr.Add(channelBuffer, i * recordSize),
                                                                  typeof(DlChannel));
                return result;
            }
            finally
            {
                Marshal.FreeHGlobal(channelBuffer);
            }
        }

        /************************************************************************************************
        * Function    : FindPhysicalChannels
        * Description : Return all candidates so preflight can distinguish zero and multiple matches.
        * Parameters  :
        *   [I] ports
        *       Enumerated channels from one backend.
        *   [I] deviceLabel
        *       Optional device label, matched without regard to case.
        *   [I] channelLabel
        *       Required channel label, matched without regard to case.
        *   [I] serialNumber
        *       Optional exact serial string, including any leading zeros.
        * Return      : A possibly empty array of all matching ports.
        * Exceptions  : A null snapshot or an empty channel label is invalid.
        * Notes       : Device labels may repeat. Use the serial number to distinguish identical labels.
        ************************************************************************************************/
        public static DlChannel[] FindPhysicalChannels(DlChannel[] ports, string deviceLabel,
                                                       string channelLabel, string serialNumber)
        {
            if (ports == null)
                throw new ArgumentNullException("ports");
            if (String.IsNullOrWhiteSpace(channelLabel))
                throw new ArgumentException("ChannelLabel is required.");
            string requiredDeviceLabel = (deviceLabel ?? "").Trim();
            string requiredSerial = (serialNumber ?? "").Trim();
            string requiredChannelLabel = channelLabel.Trim();
            List<DlChannel> matches = new List<DlChannel>();
            foreach (DlChannel candidate in ports)
            {
                if (!String.Equals(candidate.ChannelLabel, requiredChannelLabel, StringComparison.OrdinalIgnoreCase))
                    continue;
                if (requiredDeviceLabel.Length != 0 &&
                    !String.Equals(candidate.DeviceLabel, requiredDeviceLabel, StringComparison.OrdinalIgnoreCase))
                    continue;
                if (requiredSerial.Length != 0 &&
                    !String.Equals(candidate.Serial, requiredSerial, StringComparison.Ordinal))
                    continue;
                matches.Add(candidate);
            }
            return matches.ToArray();
        }

        /************************************************************************************************
        * Function    : ResolvePhysicalChannel
        * Description : Select exactly one channel from a snapshot without relying on enumeration
        *               order.
        * Parameters  :
        *   [I] ports
        *       Enumerated channels from one backend.
        *   [I] deviceLabel
        *       Optional device label, matched without regard to case.
        *   [I] channelLabel
        *       Required channel label, matched without regard to case.
        *   [I] serialNumber
        *       Optional exact serial string, including any leading zeros.
        * Return      : The unique matching DlChannel.
        * Exceptions  : Missing input, zero matches or ambiguous matches prevent selection.
        * Notes       : Device labels may repeat. Use the serial number to distinguish identical labels.
        ************************************************************************************************/
        public static DlChannel ResolvePhysicalChannel(DlChannel[] ports, string deviceLabel,
                                                       string channelLabel, string serialNumber)
        {
            DlChannel[] matches = FindPhysicalChannels(ports, deviceLabel, channelLabel, serialNumber);
            int matchCount = matches.Length;
            if (matchCount != 1)
            {
                string advice = matchCount == 0
                                    ? "Verify the labels and serial from -Mode Enumerate."
                                    : "Specify the exact DeviceLabel and a unique Serial. No port was selected.";
                throw new InvalidOperationException(
                    String.Format("DeviceLabel='{0}', ChannelLabel='{1}', Serial='{2}' matched {3} ports. {4}",
                                  deviceLabel, channelLabel, serialNumber, matchCount, advice));
            }
            return matches[0];
        }

        /************************************************************************************************
        * Function    : AddPhysicalChannel
        * Description : Create a physical channel without filtering on the device label.
        * Parameters  :
        *   [I] physicalChannelName
        *       Unique physical channel name used by the ECU profile.
        *   [I] channelLabel
        *       Required channel label from Enumerate, e.g. CAN 1.
        *   [I] serialNumber
        *       Exact device serial. Supply it to distinguish identical labels. Empty disables this filter.
        *   [I] bitrateBps
        *       Classical CAN arbitration rate in bits per second, e.g. 500000.
        *   [I] useDriverReportedTxConfirmation
        *       True selects driver-reported transmit confirmation. False selects verified
        *       confirmation.
        * Return      : Initialized PhysicalChannel owned by this backend.
        * Exceptions  : A missing, ambiguous or duplicate channel, invalid state or initialization
        *               error prevents registration.
        * Notes       : Register ECU clients before calling DiagnosticHost.Start().
        ************************************************************************************************/
        public PhysicalChannel AddPhysicalChannel(string physicalChannelName, string channelLabel,
                                                  string serialNumber, uint bitrateBps,
                                                  bool useDriverReportedTxConfirmation)
        {
            return AddPhysicalChannel(physicalChannelName, null, channelLabel, serialNumber, bitrateBps,
                          useDriverReportedTxConfirmation);
        }

        /************************************************************************************************
        * Function    : AddPhysicalChannel
        * Description : Resolve one channel and initialize the DL channel, ISO-TP manager and UDS
        *               manager for a physical channel.
        * Parameters  :
        *   [I] physicalChannelName
        *       Unique physical channel name used by the ECU profile.
        *   [I] deviceLabel
        *       Optional device label from Enumerate. Empty disables this filter.
        *   [I] channelLabel
        *       Required channel label from Enumerate, e.g. CAN 1.
        *   [I] serialNumber
        *       Exact device serial. Supply it to distinguish identical labels. Empty disables this filter.
        *   [I] bitrateBps
        *       Classical CAN arbitration rate in bits per second, e.g. 500000.
        *   [I] useDriverReportedTxConfirmation
        *       True selects driver-reported transmit confirmation. False selects verified
        *       confirmation.
        * Return      : Initialized PhysicalChannel owned by this backend.
        * Exceptions  : A missing, ambiguous or duplicate channel, invalid state or initialization
        *               error prevents registration.
        * Notes       : Register ECU clients before calling DiagnosticHost.Start().
        ************************************************************************************************/
        public PhysicalChannel AddPhysicalChannel(string physicalChannelName, string deviceLabel, string channelLabel,
                                                  string serialNumber, uint bitrateBps,
                                                  bool useDriverReportedTxConfirmation)
        {
            Owner.ValidateHostState(false);
            DlChannel channelInfo;
            try
            {
                // Direct callers can omit preflight. The application always supplies a cached snapshot.
                channelInfo = ResolvePhysicalChannel(channelSnapshot ?? EnumerateChannels(), deviceLabel,
                                                     channelLabel, serialNumber);
            }
            catch (InvalidOperationException e)
            {
                throw new InvalidOperationException(Name + " / " + physicalChannelName + " - " + e.Message, e);
            }
            bool hasExplicitDeviceSelector =
                !String.IsNullOrWhiteSpace(deviceLabel) || !String.IsNullOrWhiteSpace(serialNumber);
            foreach (PhysicalChannel existing in PhysicalChannels)
            {
                // The XL channel mask identifies a physical port across all Vector devices.
                if (existing.ChannelInfo.Id == channelInfo.Id)
                    throw new InvalidOperationException(
                        String.Format("{0} / {1} port 0x{2:X} already belongs to physical channel {3}.", Name, physicalChannelName,
                                      channelInfo.Id, existing.Name));
                // Require explicit selectors when channels may belong to different devices.
                if ((!hasExplicitDeviceSelector || !existing.HasExplicitDeviceSelector) &&
                    (String.IsNullOrEmpty(channelInfo.Serial) || existing.ChannelInfo.Serial != channelInfo.Serial))
                    throw new InvalidOperationException(Name + " / " + physicalChannelName +
                                                        (" cannot verify a shared device. Set DeviceLabel or " +
                                                         "Serial for each physical channel."));
            }
            PhysicalChannel physicalChannel = new PhysicalChannel(this, physicalChannelName, channelInfo,
                                                                  hasExplicitDeviceSelector);
            // Register the physical channel before Open so Dispose can clean up after a partial failure.
            PhysicalChannels.Add(physicalChannel);
            physicalChannel.Open(bitrateBps, useDriverReportedTxConfirmation);
            return physicalChannel;
        }

        /************************************************************************************************
        * Function    : Close
        * Description : Close physical channels in reverse order and unload the backend only after a clean
        *               shutdown.
        * Parameters  :
        *   [I/O] errors
        *       Shared list that receives each cleanup exception.
        * Return      : void
        ************************************************************************************************/
        internal void Close(List<Exception> errors)
        {
            int before = errors.Count;
            for (int i = PhysicalChannels.Count - 1; i >= 0; --i)
            {
                try
                {
                    PhysicalChannels[i].Close();
                }
                catch (Exception e)
                {
                    errors.Add(new InvalidOperationException(PhysicalChannels[i].Name + " shutdown", e));
                }
            }
            if (errors.Count == before)
            {
                try
                {
                    ThrowIfFailed(GetExportDelegate<NoArgs>(Module, "DL_Shutdown")(), Name + " shutdown");
                    FreeLibrary(Module);
                }
                catch (Exception e)
                {
                    errors.Add(e);
                }
            }
        }
    }

    // 6. PhysicalChannel represents one physical port. Its ECUs share the DL handle, TP and UDS managers, and adapter.
    public sealed class PhysicalChannel
    {
        public readonly string Name;
        public readonly DlChannel ChannelInfo;
        public readonly string BackendName;
        internal readonly bool HasExplicitDeviceSelector;
        internal readonly DiagnosticHost Owner;
        // dlModule, tpModule and udsModule are shared module handles. Each channel owns its adapter and managers.
        readonly IntPtr dlModule, tpModule, udsModule;
        readonly TpAbi tpAbiInfo;
        IntPtr udsTpAdapter, udsManager, tpManager, dlChannel;
        bool dlStarted;
        int registeredClientCount;
        // Link numbers are local to this manager. The functional map reuses endpoints by functional CAN ID.
        ushort nextEndpointId;
        readonly Dictionary<uint, ushort> functionalEndpoints = new Dictionary<uint, ushort>();
        // Retain the original allocation addresses. Aligned pointers passed to TP may point inside these blocks.
        readonly List<IntPtr> allocations = new List<IntPtr>();

        /************************************************************************************************
        * Function    : PhysicalChannel
        * Description : Bind a physical channel to the selected DL channel and borrow module handles.
        * Parameters  :
        *   [I] backend
        *       Parent DL backend.
        *   [I] physicalChannelName
        *       Physical channel name from physical_channels.json.
        *   [I] channelInfo
        *       Resolved channel record.
        *   [I] hasExplicitDeviceSelector
        *       True if the caller supplied a device label or serial.
        * Return      : Constructor. Initializes this PhysicalChannel.
        ************************************************************************************************/
        internal PhysicalChannel(CanBackend backend, string physicalChannelName, DlChannel channelInfo,
                                 bool hasExplicitDeviceSelector)
        {
            BackendName = backend.Name;
            HasExplicitDeviceSelector = hasExplicitDeviceSelector;
            Owner = backend.Owner;
            Name = physicalChannelName;
            ChannelInfo = channelInfo;
            dlModule = backend.Module;
            tpModule = Owner.tpModule;
            udsModule = Owner.udsModule;
            tpAbiInfo = Owner.tpAbiInfo;
        }

        /************************************************************************************************
        * Function    : AllocateAlignedStorage
        * Description : Allocate aligned, zero-initialized unmanaged storage owned by the physical channel.
        * Parameters  :
        *   [I] byteCount
        *       Usable storage length in bytes.
        *   [I] alignment
        *       Required power-of-two alignment in bytes.
        * Return      : Aligned pointer valid until channel shutdown.
        * Exceptions  : Invalid size, invalid alignment or allocation failure.
        ************************************************************************************************/
        IntPtr AllocateAlignedStorage(uint byteCount, uint alignment)
        {
            if (byteCount == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 ||
                byteCount > int.MaxValue - alignment)
                throw new InvalidOperationException("Invalid ABI storage");
            IntPtr raw = Marshal.AllocHGlobal((int)(byteCount + alignment));
            allocations.Add(raw);
            // Zero-extend 32-bit addresses before rounding up. A valid Win32 pointer may have its high bit set.
            ulong address = IntPtr.Size == 4 ? (ulong)(uint)raw.ToInt32() : (ulong)raw.ToInt64();
            ulong aligned = (address + alignment - 1) & ~((ulong)alignment - 1);
            IntPtr alignedPointer =
                IntPtr.Size == 4 ? new IntPtr(unchecked((int)aligned)) : new IntPtr(unchecked((long)aligned));
            // Reuse a zero-filled array of at most 64 KiB to clear larger regions in chunks.
            byte[] zeros = new byte[Math.Min((int)byteCount, 65536)];
            for (uint offset = 0; offset < byteCount;)
            {
                int chunkSize = (int)Math.Min((uint)zeros.Length, byteCount - offset);
                Marshal.Copy(zeros, 0, IntPtr.Add(alignedPointer, (int)offset), chunkSize);
                offset += (uint)chunkSize;
            }
            return alignedPointer;
        }

        /************************************************************************************************
        * Function    : Open
        * Description : Initialize the CAN channel and connect the UDS and TP managers through the
        *               adapter.
        * Parameters  :
        *   [I] bitrateBps
        *       Classical CAN arbitration rate in bits per second, e.g. 500000.
        *   [I] useDriverReportedTxConfirmation
        *       True selects driver-reported transmit confirmation. False selects verified
        *       confirmation.
        * Return      : void
        * Exceptions  : A failed DL, TP or UDS operation aborts setup. Dispose the host to release
        *               acquired resources.
        ************************************************************************************************/
        internal void Open(uint bitrateBps, bool useDriverReportedTxConfirmation)
        {
            uint driverStatus;
            // ChannelInfo.Id comes from enumeration. resultCode reports the DL result and driverStatus carries the vendor status when available.
            int resultCode =
                GetExportDelegate<OpenDl>(dlModule, "DL_OpenChannel")(ChannelInfo.Id, out dlChannel, out driverStatus);
            ThrowIfFailed(resultCode, Name + " DL_OpenChannel driver=" + driverStatus);
            DlConfig dlConfig;
            ThrowIfFailed(GetExportDelegate<DefaultDl>(dlModule, "DL_InitDefaults")(out dlConfig),
                          Name + " / DL_InitDefaults");
            // Start from DL defaults. Select classic CAN and override the arbitration rate and transmit confirmation policy.
            dlConfig.Mode = 0;
            dlConfig.ArbitrationBitrate = bitrateBps;
            dlConfig.ConfirmMode = (byte)(useDriverReportedTxConfirmation ? 1 : 0);
            resultCode = GetExportDelegate<InitDl>(dlModule, "DL_InitChannel")(dlChannel, ref dlConfig,
                                                                               out driverStatus);
            ThrowIfFailed(resultCode, Name + " DL_InitChannel driver=" + driverStatus);
            // Step 1. Give the UDS adapter the TP request, abort, process and deadline addresses. This step sends no frames.
            Api api =
                new Api { Abi = GetExportAddress(tpModule, "can_iso_tp_get_abi_info"),
                          Request = GetExportAddress(tpModule, "can_iso_tp_N_USData_request"),
                          AbortTx = GetExportAddress(tpModule, "can_iso_tp_abort_tx"),
                          AbortRx = GetExportAddress(tpModule, "can_iso_tp_abort_rx"),
                          Process = GetExportAddress(tpModule, "can_iso_tp_manager_process"),
                          Deadline = GetExportAddress(tpModule, "can_iso_tp_manager_get_next_deadline_us") };
            ThrowIfFailed(
                GetExportDelegate<CreateAdapter>(udsModule, "uds_tp_adapter_create")(ref api, out udsTpAdapter),
                Name + " / uds_tp_adapter_create");
            // Step 2. Supply the adapter transport to UDS and share the DL_GetTimeUs microsecond clock with TP.
            UdsManager udsManagerConfig;
            GetExportDelegate<DefaultUdsManager>(udsModule, "uds_manager_init_defaults")(out udsManagerConfig);
            ThrowIfFailed(GetExportDelegate<AdapterTransport>(udsModule, "uds_tp_adapter_get_transport")(
                              udsTpAdapter, out udsManagerConfig.Transport),
                          Name + " / uds_tp_adapter_get_transport");
            udsManagerConfig.Clock = GetExportAddress(dlModule, "DL_GetTimeUs");
            ThrowIfFailed(GetExportDelegate<CreateUdsManager>(udsModule, "uds_manager_create")(
                              ref udsManagerConfig, out udsManager),
                          Name + " / uds_manager_create");
            // Step 3. Route TP frames through DL_L_Data_request. Wake signals the UDS worker. Dispatch=1 requires process calls.
            TpManager tpManagerConfig =
                new TpManager { Context = udsTpAdapter, Clock = udsManagerConfig.Clock,
                                Request = GetExportAddress(dlModule, "DL_L_Data_request"),
                                Wake = GetExportAddress(udsModule, "uds_tp_wake_worker"),
                                Scheduler = new Scheduler { Retry = 1000, Burst = 4, Dispatch = 1 } };
            ThrowIfFailed(GetExportDelegate<CreateTpManager>(tpModule, "can_iso_tp_manager_create_in_storage")(
                              AllocateAlignedStorage(tpAbiInfo.Manager, tpAbiInfo.ManagerAlign),
                              new UIntPtr(tpAbiInfo.Manager), ref tpManagerConfig, out tpManager),
                          Name + " / can_iso_tp_manager_create_in_storage");
            // Both managers now exist. Attach their handles to the adapter.
            ThrowIfFailed(GetExportDelegate<Attach>(udsModule, "uds_tp_adapter_attach")(udsTpAdapter,
                                                                                        udsManager, tpManager),
                          Name + " / uds_tp_adapter_attach");
        }

        /************************************************************************************************
        * Function    : AddTpLink
        * Description : Create one ISO-TP link and bind it to the UDS adapter and DL channel.
        * Parameters  :
        *   [I] ecuConfig
        *       CAN identifiers, timers, flow control and buffer limits.
        *   [I] isFunctional
        *       True creates a transmit-only functional link. False creates a physical link.
        * Return      : Nonzero endpoint number unique on this physical channel.
        * Exceptions  : Invalid CAN ID, exhausted storage or a failed link binding.
        ************************************************************************************************/
        ushort AddTpLink(EcuConfig ecuConfig, bool isFunctional)
        {
            ushort tpEndpointId = checked(++nextEndpointId);
            uint bufferSize = ecuConfig.Capacity;
            TpChannel tpChannelConfig;
            GetExportDelegate<DefaultTpChannel>(tpModule, "can_iso_tp_init_defaults")(out tpChannelConfig);
            tpChannelConfig.Address.Tx = CreateCanId(ecuConfig.Tx);
            tpChannelConfig.Address.Rx = CreateCanId(ecuConfig.Rx);
            tpChannelConfig.Address.Functional = CreateCanId(ecuConfig.Functional);
            tpChannelConfig.Address.Mode = isFunctional ? 1u : 0u;
            // Both link types receive transmit confirmations. Only physical links register PDU and first-frame receive callbacks.
            tpChannelConfig.Callbacks.Confirm = GetExportAddress(udsModule, "uds_tp_N_USData_confirm");
            tpChannelConfig.Callbacks.Indication =
                isFunctional ? IntPtr.Zero : GetExportAddress(udsModule, "uds_tp_N_USData_indication");
            tpChannelConfig.Callbacks.FF =
                isFunctional ? IntPtr.Zero : GetExportAddress(udsModule, "uds_tp_N_USData_FF_indication");
            // Apply the ECU's TP timers and flow control settings. This example fixes the maximum transmit DLC at 8.
            tpChannelConfig.Timing = ecuConfig.Tp;
            tpChannelConfig.Flow.BS = ecuConfig.BS;
            tpChannelConfig.Flow.STmin = ecuConfig.STmin;
            tpChannelConfig.Flow.WftMax = ecuConfig.WftMax;
            tpChannelConfig.Flow.Dlc = 8;
            tpChannelConfig.Padding.TxByte = ecuConfig.Padding;
            // Each physical link owns a reassembly buffer. Functional links need neither a receive buffer nor physical state storage.
            tpChannelConfig.RxBuffer = isFunctional ? IntPtr.Zero : AllocateAlignedStorage(bufferSize, 8);
            tpChannelConfig.Capacity = isFunctional ? 0 : bufferSize;
            IntPtr link;
            ThrowIfFailed(
                GetExportDelegate<AddTpChannel>(tpModule, "can_iso_tp_manager_add_channel_in_storage")(
                    tpManager, tpEndpointId, AllocateAlignedStorage(tpAbiInfo.Link, tpAbiInfo.LinkAlign),
                    new UIntPtr(tpAbiInfo.Link),
                    isFunctional ? IntPtr.Zero
                                 : AllocateAlignedStorage(tpAbiInfo.Physical, tpAbiInfo.PhysicalAlign),
                    new UIntPtr(isFunctional ? 0 : tpAbiInfo.Physical), ref tpChannelConfig, out link),
                Name + " / can_iso_tp_manager_add_channel_in_storage");
            // Map the endpoint number to the TP link in UDS, then bind the same link address to the DL handle.
            ThrowIfFailed(GetExportDelegate<Bind>(udsModule, "uds_tp_adapter_bind")(
                              udsTpAdapter, tpEndpointId, link, (byte)(isFunctional ? 1 : 0)),
                          Name + " / uds_tp_adapter_bind");
            ThrowIfFailed(GetExportDelegate<TwoHandles>(dlModule, "DL_BindLink")(dlChannel, link),
                          Name + " / DL_BindLink");

            return tpEndpointId;
        }

        /************************************************************************************************
        * Function    : AddEcuClient
        * Description : Register a UDS client with its own physical TP link and optional shared
        *               functional link.
        * Parameters  :
        *   [I] ecuName
        *       Unique ECU alias.
        *   [I] ecuConfig
        *       Validated UDS, TP and flow settings.
        * Return      : Registered EcuClient.
        * Exceptions  : Duplicate ECU name, invalid capacity or a native setup error.
        ************************************************************************************************/
        public EcuClient AddEcuClient(string ecuName, EcuConfig ecuConfig)
        {
            Owner.ValidateHostState(false);
            // The native UDS client requires at least two request bytes and a nonempty response buffer.
            if (ecuConfig == null || ecuConfig.Capacity < 2 || ecuConfig.Capacity > Int32.MaxValue ||
                Owner.clients.ContainsKey(ecuName))
                throw new ArgumentException("Invalid or duplicate client: " + ecuName);
            UdsClient udsClientConfig;
            GetExportDelegate<DefaultUdsClient>(udsModule, "uds_client_init_defaults")(out udsClientConfig);
            udsClientConfig.Timing = ecuConfig.Uds;
            udsClientConfig.Physical = AddTpLink(ecuConfig, false);
            // Workflows may also request a functional TX lane with automatic keep-alive disabled.
            if (ecuConfig.KeepAlive == 2 || ecuConfig.FunctionalRequests)
            {
                ushort functionalEndpointId;
                if (!functionalEndpoints.TryGetValue(ecuConfig.Functional, out functionalEndpointId))
                {
                    functionalEndpointId = AddTpLink(ecuConfig, true);
                    functionalEndpoints.Add(ecuConfig.Functional, functionalEndpointId);
                }
                udsClientConfig.Functional = functionalEndpointId;
            }
            udsClientConfig.KeepAlive = ecuConfig.KeepAlive;
            // Capacity limits both request and response sizes. Each client also owns a managed response buffer.
            udsClientConfig.TxMax = udsClientConfig.RxMax = ecuConfig.Capacity;
            IntPtr clientHandle;
            ThrowIfFailed(GetExportDelegate<CreateUdsClient>(udsModule, "uds_client_create")(
                              udsManager, ref udsClientConfig, out clientHandle),
                          Name + " / uds_client_create ECU=" + ecuName);
            EcuClient result =
                new EcuClient(this, ecuName, clientHandle, ecuConfig.Capacity, ecuConfig.Uds.S3Server);
            Owner.clients.Add(ecuName, result);
            registeredClientCount++;
            return result;
        }

        /************************************************************************************************
        * Function    : Start
        * Description : Register DL callbacks, start the channel and then start the UDS worker.
        * Parameters  : None
        * Return      : void
        * Exceptions  : Each failure reports the layer, native symbol, physical channel, backend, labels, serial and
        *               client count.
        ************************************************************************************************/
        internal void Start()
        {
            string context = String.Format(
                "PhysicalChannel={0} Backend={1} DeviceLabel='{2}' ChannelLabel='{3}' Serial='{4}' ChannelId=0x{5:X} Clients={6}",
                Name, BackendName, ChannelInfo.DeviceLabel, ChannelInfo.ChannelLabel,
                ChannelInfo.Serial, ChannelInfo.Id, registeredClientCount);
            DlCallbacks dlCallbacks =
                new DlCallbacks { Manager = tpManager,
                                  Indication =
                                      GetExportAddress(tpModule, "can_iso_tp_manager_L_Data_indication"),
                                  Confirm = GetExportAddress(tpModule, "can_iso_tp_manager_L_Data_confirm") };
            // Inspect resultCode immediately after each call before the next layer starts.
            SetDlCallbacks setCallbacks = GetExportDelegate<SetDlCallbacks>(dlModule, "DL_SetCallbacks");
            int resultCode = setCallbacks(dlChannel, ref dlCallbacks);
            ThrowIfFailed(resultCode, "[DL] DL_SetCallbacks " + context);

            OneHandle startChannel = GetExportDelegate<OneHandle>(dlModule, "DL_StartChannel");
            resultCode = startChannel(dlChannel);
            ThrowIfFailed(resultCode, "[DL] DL_StartChannel " + context);
            dlStarted = true;

            OneHandle startUdsManager = GetExportDelegate<OneHandle>(udsModule, "uds_manager_start");
            resultCode = startUdsManager(udsManager);
            ThrowIfFailed(resultCode, "[UDS] uds_manager_start " + context);
        }

        /************************************************************************************************
        * Function    : Close
        * Description : Stop UDS, drain TP, stop DL and release the native objects in dependency order.
        * Parameters  : None
        * Return      : void
        * Exceptions  : A stop timeout or native error interrupts cleanup to avoid freeing active
        *               storage.
        ************************************************************************************************/
        internal void Close()
        {
            if (udsManager != IntPtr.Zero)
                ThrowIfFailed(GetExportDelegate<OneHandle>(udsModule, "uds_manager_stop")(udsManager),
                              Name + " / uds_manager_stop");
            if (tpManager != IntPtr.Zero)
            {
                // Mode 1 selects TP_STOP_DRAIN with 1000 ms for outstanding DL confirmations. The outer loop allows 3000 ms.
                ThrowIfFailed(
                    GetExportDelegate<StopTp>(tpModule, "can_iso_tp_manager_request_stop")(tpManager, 1, 1000),
                    Name + " / can_iso_tp_manager_request_stop");
                uint state = 0;
                var shutdownTimer = System.Diagnostics.Stopwatch.StartNew();
                do
                {
                    // The UDS worker has stopped. Advance TP here until state 3 (TP_MANAGER_STOPPED).
                    GetExportDelegate<OneHandle>(tpModule, "can_iso_tp_manager_process")(tpManager);
                    ThrowIfFailed(GetExportDelegate<StateTp>(tpModule, "can_iso_tp_manager_get_state")(
                                      tpManager, out state),
                                  Name + " / can_iso_tp_manager_get_state");
                    if (state == 3)
                        break;
                    Thread.Sleep(1);
                } while (shutdownTimer.ElapsedMilliseconds < 3000);
                if (state != 3)
                    throw new InvalidOperationException("TP stop timed out; native storage retained");
            }
            // Stop DL callbacks and notify TP that DL is quiescent before destroying TP and releasing link storage.
            if (dlStarted)
            {
                ThrowIfFailed(GetExportDelegate<HandleUInt>(dlModule, "DL_StopChannel")(dlChannel, 1000),
                              Name + " / DL_StopChannel");
                dlStarted = false;
            }
            if (tpManager != IntPtr.Zero)
            {
                ThrowIfFailed(
                    GetExportDelegate<OneHandle>(tpModule, "can_iso_tp_manager_dl_quiesced")(tpManager),
                    Name + " / can_iso_tp_manager_dl_quiesced");
                ThrowIfFailed(GetExportDelegate<OneHandle>(tpModule, "can_iso_tp_manager_destroy")(tpManager),
                              Name + " / can_iso_tp_manager_destroy");
                tpManager = IntPtr.Zero;
            }
            if (dlChannel != IntPtr.Zero)
            {
                ThrowIfFailed(GetExportDelegate<OneHandle>(dlModule, "DL_CloseChannel")(dlChannel),
                              Name + " / DL_CloseChannel");
                dlChannel = IntPtr.Zero;
            }
            if (udsTpAdapter != IntPtr.Zero)
            {
                ThrowIfFailed(GetExportDelegate<OneHandle>(udsModule, "uds_tp_adapter_destroy")(udsTpAdapter),
                              Name + " / uds_tp_adapter_destroy");
                udsTpAdapter = IntPtr.Zero;
            }
            if (udsManager != IntPtr.Zero)
            {
                ThrowIfFailed(GetExportDelegate<OneHandle>(udsModule, "uds_manager_destroy")(udsManager),
                              Name + " / uds_manager_destroy");
                udsManager = IntPtr.Zero;
            }
            // All owners have released their references. Free each original pointer recorded by Storage.
            foreach (IntPtr allocation in allocations)
                Marshal.FreeHGlobal(allocation);
            allocations.Clear();
        }
    }

    // 7. Configuration, result and client objects shared with PowerShell
    // New-EcuConfig populates EcuConfig. Tx, Rx and Functional hold numeric CAN IDs. Capacity maps to PduCapacity in bytes.
    public sealed class EcuConfig
    {
        // Uds.KeepAlive selects a native client policy. It is not a field of the UDS timing ABI.
        public uint Tx, Rx, Functional, KeepAlive, Capacity;
        public bool FunctionalRequests; // Bind shared functional TX for explicit requests.
        // These Tp settings configure flow control and padding separately from TpTiming.
        public byte BS, STmin, WftMax, Padding;
        public Timing Uds;
        public TpTiming Tp;
    }

    // Reply captures one transaction. Bytes contains the UDS PDU. Success reflects UDS status only. Validate the payload separately.
    public sealed class Reply
    {
        public string Name;
        public byte[] Bytes;
        public Result Info;
        public string Message;
        // True only when the UDS layer reports a successful transaction.
        public bool Success
        {
            get {
                return Info.Status == 0;
            }
        }
    }

    // Each ECU can have one uncollected transaction. Call SubmitRequest on several clients before calling WaitForResult on each.
    public sealed class EcuClient
    {
        public readonly string Name;
        public readonly PhysicalChannel PhysicalChannel;
        // ServerTimeout holds S3Server in ms. pendingTransactionId stores the local transaction ID, with zero indicating no outstanding request.
        public readonly uint ServerTimeout;
        readonly IntPtr clientHandle;
        readonly byte[] responseBuffer;
        ulong pendingTransactionId;
        readonly Submit submitRequest;
        readonly HandleUInt waitForCompletion;
        readonly HandleUInt setSession, setKeepAlive; // Bound once per client, owned by the host.
        readonly Collect collectResult;
        readonly ErrorString getErrorText;

        /************************************************************************************************
        * Function    : EcuClient
        * Description : Bind the native request functions and allocate a reusable response buffer.
        * Parameters  :
        *   [I] physicalChannel
        *       Owning physical CAN channel.
        *   [I] ecuName
        *       ECU alias.
        *   [I] handle
        *       Native UDS client handle.
        *   [I] capacity
        *       Maximum response length in bytes.
        *   [I] serverTimeoutMs
        *       S3Server in milliseconds, or zero when unknown.
        * Return      : Constructor. Initializes this EcuClient.
        ************************************************************************************************/
        internal EcuClient(PhysicalChannel physicalChannel, string ecuName, IntPtr handle, uint capacity, uint serverTimeoutMs)
        {
            PhysicalChannel = physicalChannel;
            Name = ecuName;
            clientHandle = handle;
            ServerTimeout = serverTimeoutMs;
            responseBuffer = new byte[capacity];
            IntPtr udsModule = physicalChannel.Owner.udsModule;
            setSession = GetExportDelegate<HandleUInt>(udsModule, "uds_client_set_session");
            setKeepAlive = GetExportDelegate<HandleUInt>(udsModule, "uds_client_set_keep_alive");
            submitRequest = GetExportDelegate<Submit>(udsModule, "uds_client_request_async");
            waitForCompletion = GetExportDelegate<HandleUInt>(udsModule, "uds_client_wait");
            collectResult = GetExportDelegate<Collect>(udsModule, "uds_client_get_result");
            getErrorText = GetExportDelegate<ErrorString>(udsModule, "uds_get_error_string");
        }

        /************************************************************************************************
        * Function    : SubmitRequest
        * Description : Submit one asynchronous request on an idle client.
        * Parameters  :
        *   [I] requestPdu
        *       UDS payload starting with the SID. Omit ISO-TP headers.
        *   [I] echoByteCount
        *       Bytes after the SID to verify in a positive reply. Use 1 for 10 03 and 2 for 22 F1 90.
        *   [I] timeoutMs
        *       Total deadline in milliseconds. Zero selects the configured RequestTimeout.
        * Return      : UInt64 transaction ID confirming acceptance only.
        * Exceptions  : Invalid host state, busy client, empty payload or submission failure.
        * Notes       : Collect the final outcome with WaitForResult().
        ************************************************************************************************/
        public ulong SubmitRequest(byte[] requestPdu, uint echoByteCount, uint timeoutMs)
        {
            return SubmitRequestWithOptions(requestPdu, echoByteCount, timeoutMs, false, false);
        }

        // [I] session is a local scheduling hint after an unconfirmed, suppressed session change.
        public void SetSession(uint session)
        {
            PhysicalChannel.Owner.ValidateHostState(true);
            ThrowIfFailed(setSession(clientHandle, session), Name + " / uds_client_set_session");
        }

        // [I] mode selects disabled, physical sequential or shared functional TesterPresent.
        public void SetKeepAlive(uint mode)
        {
            PhysicalChannel.Owner.ValidateHostState(true);
            ThrowIfFailed(setKeepAlive(clientHandle, mode), Name + " / uds_client_set_keep_alive");
        }

        // [I] The caller supplies the complete PDU with SPRMIB already encoded where applicable.
        // [O] The transaction ID confirms admission only. Collect on this client's physical RX.
        public ulong SubmitRequestWithOptions(byte[] requestPdu, uint echoByteCount, uint timeoutMs,
                                               bool functional, bool suppressPositiveResponse)
        {
            PhysicalChannel.Owner.ValidateHostState(true);
            if (pendingTransactionId != 0 || requestPdu == null || requestPdu.Length == 0)
                throw new InvalidOperationException(Name + " busy or empty request");
            Options requestOptions = new Options { Echo = echoByteCount, Timeout = timeoutMs };
            if (functional && requestPdu.Length > 7)
                throw new ArgumentException("Classical CAN functional requests must fit one single frame.");
            if (suppressPositiveResponse && (requestPdu.Length < 2 || (requestPdu[1] & 0x80) == 0))
                throw new ArgumentException("Encode the suppress-positive-response bit in the subfunction.");
            // These values match UDS_REQUEST_* in uds.h. Existing three-argument callers use zero.
            requestOptions.Flags = (functional ? 4u : 0u) | (suppressPositiveResponse ? 3u : 0u);
            ulong transactionId;
            int resultCode = submitRequest(clientHandle, requestPdu, (uint)requestPdu.Length,
                                           ref requestOptions, out transactionId);
            ThrowIfFailed(resultCode, Name + " / uds_client_request_async");
            // Record the transaction ID only after successful submission so a failed call leaves the client available.
            pendingTransactionId = transactionId;
            return transactionId;
        }

        /************************************************************************************************
        * Function    : WaitForResult
        * Description : Wait for the active transaction and consume its final result.
        * Parameters  : None
        * Return      : Reply containing response bytes, status, NRC, timing and transaction ID.
        * Exceptions  : No outstanding request, failed wait or inconsistent transaction metadata.
        * Notes       : The UDS worker handles NRC 0x78 and protocol deadlines. An ECU rejection is a
        *               valid final result.
        ************************************************************************************************/
        public Reply WaitForResult()
        {
            PhysicalChannel.Owner.ValidateHostState(true);
            if (pendingTransactionId == 0)
                throw new InvalidOperationException(Name + " has no pending request");
            // UInt32.MaxValue removes the caller's wait limit. UDS still enforces the configured transaction timeout.
            ThrowIfFailed(waitForCompletion(clientHandle, UInt32.MaxValue), Name + " / uds_client_wait");
            Result result;
            int resultCode =
                collectResult(clientHandle, responseBuffer, (uint)responseBuffer.Length, out result);
            // Check both the status and transaction ID. An ECU rejection or timeout can be a valid final result.
            if (resultCode != result.Status || result.Transaction != pendingTransactionId)
                throw new InvalidOperationException(
                    Name + " / uds_client_get_result inconsistent result: " + resultCode);
            pendingTransactionId = 0;
            // Copy only the current reply before reusing buffer. If the reported length exceeds capacity, keep Info and return empty Bytes.
            byte[] bytes = new byte[result.Length <= responseBuffer.Length ? result.Length : 0u];
            Array.Copy(responseBuffer, bytes, bytes.Length);
            return new Reply { Name = Name, Info = result, Bytes = bytes,
                               Message = Marshal.PtrToStringAnsi(getErrorText(resultCode)) };
        }

        /************************************************************************************************
        * Function    : ExecuteRequest
        * Description : Submit a request and synchronously collect its result.
        * Parameters  :
        *   [I] requestPdu
        *       UDS payload starting with the SID. Omit ISO-TP headers.
        *   [I] echoByteCount
        *       Bytes after the SID to verify in a positive reply. Use 1 for 10 03 and 2 for 22 F1 90.
        *   [I] timeoutMs
        *       Total deadline in milliseconds. Zero selects the configured RequestTimeout.
        * Return      : Reply with the final diagnostic outcome.
        * Exceptions  : Submission or result collection fails.
        * Notes       : For concurrency, submit all requests first and then collect their results.
        ************************************************************************************************/
        public Reply ExecuteRequest(byte[] requestPdu, uint echoByteCount, uint timeoutMs)
        {
            SubmitRequest(requestPdu, echoByteCount, timeoutMs);
            return WaitForResult();
        }
    }

    /************************************************************************************************
    * Function    : LoadLibraryExW
    * Description : Load a Windows DLL with a restricted dependency search path.
    * Parameters  :
    *   [I] path
    *       Absolute DLL path.
    *   [I] file
    *       Reserved. Pass zero.
    *   [I] flags
    *       Windows DLL search flags.
    * Return      : Module handle or zero on failure.
    ************************************************************************************************/
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    static extern IntPtr LoadLibraryExW(string path, IntPtr file, uint flags);

    // DL_Capabilities contains 4 flag bytes and a 32-byte inline name. Each channel also has its own Capabilities flags.
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Ansi)]
    struct CapsInfo
    {
        public uint Flags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string Backend;
    }

    /************************************************************************************************
    * Function    : GetCaps
    * Description : Query DL backend capabilities.
    * Parameters  :
    *   [O] caps
    *       Backend name and feature flags.
    * Return      : Native status code. Zero indicates success.
    ************************************************************************************************/
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetCaps(out CapsInfo caps);

    /************************************************************************************************
    * Function    : EnumeratePhysicalChannels
    * Description : Enumerate a physical backend independently of UDS and TP. Shut down the module
    *               before returning.
    * Parameters  :
    *   [I] backendName
    *       Peak, Vector, ControlCAN or Kvaser.
    *   [I] modulePath
    *       Path to the physical DL library.
    *   [I] deviceType
    *       ControlCAN board type, 3 or 4. Ignored for automatic selection.
    *   [I] deviceIndex
    *       Zero-based ControlCAN device index. Ignored for automatic selection.
    *   [I] log
    *       Required synchronous callback for diagnostic messages.
    * Return      : Array of DlChannel records, empty if none are found.
    * Exceptions  : Invalid selector or a failed load, ABI check, enumeration or shutdown.
    ************************************************************************************************/
    public static DlChannel[] EnumeratePhysicalChannels(string backendName, string modulePath, uint deviceType,
                                                        uint deviceIndex, Action<string> log)
    {
        if (log == null)
            throw new ArgumentNullException("log");
        bool useSelector = backendName == "ControlCAN";
        if (!useSelector && backendName != "Peak" && backendName != "Vector" && backendName != "Kvaser")
            throw new ArgumentException("Unknown backend");
        // The legacy VCI adapter supports types 3 and 4. The device index occupies 24 bits in the channel ID.
        if (useSelector && ((deviceType != 3 && deviceType != 4) || deviceIndex > 0xffffff))
            throw new ArgumentException("Invalid ControlCAN type/index");
        // 0x1100 combines the DLL directory and default search directories. Capture the Win32 error immediately on failure.
        IntPtr module = LoadLibraryExW(Path.GetFullPath(modulePath), IntPtr.Zero, 0x1100);
        if (module == IntPtr.Zero)
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        IntPtr selector = IntPtr.Zero;
        NoArgs shutdown = null;
        bool canUnload = true;
        bool enumerationStarted = false;
        try
        {
            DlAbi abi;
            // Check the ABI before reading records. Expects DL ABI 2, four-byte x86 pointers and 144-byte channel records.
            int resultCode =
                GetExportDelegate<GetDlAbi>(module, "DL_GetAbiInfo")(out abi, GetSizeUIntPtr(typeof(DlAbi)));
            log(String.Format("DL_GetAbiInfo rc={0} version={1} pointer={2} channelBytes={3}", resultCode,
                              abi.Version, abi.Pointer, abi.ChannelInfo));
            ThrowIfFailed(resultCode, "DL_GetAbiInfo");
            if (abi.Version != 2 || abi.Pointer != IntPtr.Size ||
                abi.ChannelInfo != GetSizeUInt32(typeof(DlChannel)) || abi.Selector != 8 ||
                abi.Capabilities != GetSizeUInt32(typeof(CapsInfo)))
                throw new InvalidOperationException("DL ABI mismatch");
            // Resolve shutdown before enumeration. A successful capability query alone does not establish the number of channels.
            shutdown = GetExportDelegate<NoArgs>(module, "DL_Shutdown");
            CapsInfo caps;
            resultCode = GetExportDelegate<GetCaps>(module, "DL_GetCapabilities")(out caps);
            log(String.Format("DL_GetCapabilities rc={0} backend={1} flags=0x{2:X8}", resultCode, caps.Backend,
                              caps.Flags));
            ThrowIfFailed(resultCode, "DL_GetCapabilities");
            if (useSelector)
            {
                // DL_DeviceSelector holds two adjacent uint32_t values. The type starts at byte 0 and the device index at byte 4.
                // ControlCAN briefly opens the device to read board information. Peak, Vector and Kvaser require a null selector.
                selector = Marshal.AllocHGlobal(8);
                Marshal.WriteInt32(selector, 0, (int)deviceType);
                Marshal.WriteInt32(selector, 4, (int)deviceIndex);
                log("selector type=" + deviceType + " index=" + deviceIndex);
            }
            else
                log("selector=NULL");
            // Step into CanBackend.ReadChannelSnapshot here. To follow the native call, set a breakpoint in DL_EnumerateChannels.
            enumerationStarted = true;
            return CanBackend.ReadChannelSnapshot(module, backendName, selector, log);
        }
        catch (Exception error)
        {
            // Keep the original exception and codes. The caller can classify ABI and scan failures.
            error.Data["EnumerationStatus"] = enumerationStarted ? "ENUMERATION_FAILED" : "LOAD_FAILED";
            throw;
        }
        finally
        {
            // ReadChannelSnapshot has copied the records into managed memory. Free the selector on both successful and exceptional exits.
            if (selector != IntPtr.Zero)
                Marshal.FreeHGlobal(selector);
            try
            {
                if (shutdown != null)
                {
                    // Prevent unloading while shutdown is in progress. Only a zero DL_Shutdown result allows FreeLibrary.
                    canUnload = false;
                    int result = shutdown();
                    canUnload = result == 0;
                    log("DL_Shutdown rc=" + result);
                    ThrowIfFailed(result, "DL_Shutdown (module retained)");
                }
            }
            finally
            {
                if (canUnload)
                    FreeLibrary(module);
            }
        }
    }
}
