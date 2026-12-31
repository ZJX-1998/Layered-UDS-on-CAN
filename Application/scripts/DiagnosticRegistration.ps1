# DiagnosticRegistration.ps1 | Register validated resources and export diagnostic reports.
. (Join-Path $PSScriptRoot 'ConfigurationValidation.ps1')

<#
************************************************************************************************
* Function    : Register-CanBackend
* Description : Load each backend referenced by the physical channels once per host.
* Parameters  :
*   [I/O] DiagnosticHost
*       Host that owns each registered module until disposal.
*   [I] Topology
*       Validated physical devices and channels from Import-CanTopology.
*   [I] ProjectRoot
*       Parent directory of the DL exports.
*   [I] Configuration
*       Release or Debug build folder.
*   [I/O] LoadErrors
*       Optional dictionary for per-backend loader errors passed to Register-PhysicalChannel.
* Return      : Hashtable of CanBackend instances indexed by canonical backend name.
*               Failed backends are omitted and their errors are collected for preflight.
* Notes       : Each physical device keeps its own serial, even when devices share a backend.
************************************************************************************************
#>
function Register-CanBackend {
    param(
        $DiagnosticHost, $Topology, [string]$ProjectRoot,
        [string]$Configuration, $LoadErrors = @{}
    )
    $backendsByName = @{}
    foreach ($channelConfig in $Topology.ChannelConfigsByName.psbase.Values) {
        $backendName = $channelConfig.PhysicalDevice.Backend
        if ($backendsByName.ContainsKey($backendName) -or $LoadErrors.ContainsKey($backendName)) { continue }
        $modulePath = Join-Path $ProjectRoot "DL/export/x86/$Configuration/DL_$backendName.dll"
        Write-Host "[BACKEND] Name=$backendName Module=$modulePath"
        try {
            $moduleFullPath = (Resolve-Path -LiteralPath $modulePath -ErrorAction Stop).Path
            $module = $DiagnosticHost.AddBackend($backendName, $moduleFullPath)
            $backendsByName.Add($backendName, $module)
        } catch {
            $LoadErrors[$backendName] = $_.Exception.GetBaseException().Message
        }
    }
    Write-Host ('[CONFIG] PhysicalDevices={0} PhysicalChannels={1} LoadedBackends={2}' -f
        $Topology.PhysicalDevicesByName.psbase.Count, $Topology.ChannelConfigsByName.psbase.Count, $backendsByName.Count)
    return $backendsByName
}

<#
************************************************************************************************
* Function    : Register-PhysicalChannel
* Description : Scan every required backend once, report all matches and open channels only
*               after complete preflight.
* Parameters  :
*   [I/O] BackendsByName
*       Loaded modules indexed by canonical backend name.
*   [I] Topology
*       Validated physical devices and channel selectors.
*   [I] LoadErrors
*       Optional loader failures collected by Register-CanBackend.
*   [I/O] Enumeration
*       Optional report dictionary populated before any channel is opened.
* Return      : Hashtable of open channels indexed by the aliases referenced by ECU profiles.
* Exceptions  : Unresolved required ports prevent all opens. A native open failure is
*               propagated to the owner for cleanup.
************************************************************************************************
#>
function Register-PhysicalChannel($BackendsByName, $Topology, $LoadErrors = @{}, $Enumeration = @{}) {
    . (Join-Path $PSScriptRoot 'ChannelMatching.ps1')
    $scans = [ordered]@{}
    foreach ($config in $Topology.ChannelConfigsByName.psbase.Values) {
        $name = $config.PhysicalDevice.Backend
        if ($scans.Contains($name)) { continue }
        if (!$BackendsByName.ContainsKey($name)) {
            $reason = $LoadErrors[$name]
            if (!$reason) { $reason = "No DL module registered for '$name'." }
            $scans[$name] = New-BackendScan $name $null 'LOAD_FAILED' $reason
            continue
        }
        try {
            $ports = $BackendsByName[$name].EnumerateChannels()
            $scans[$name] = New-BackendScan $name $ports
        } catch {
            $scans[$name] = New-BackendScan $name $null 'ENUMERATION_FAILED' $_.Exception.GetBaseException().Message
        }
    }

    $report = Resolve-ChannelTopology $Topology $scans
    foreach ($property in $report.PSObject.Properties) { $Enumeration[$property.Name] = $property.Value }
    Write-EnumerationSummary $report
    $failures = @($report.Channels | Where-Object { $_.Status -ne 'MATCHED' })
    if ($failures.Count) {
        $details = foreach ($failure in $failures) {
            "$($failure.PhysicalChannel) [$($failure.Status)] $($failure.Detail)".TrimEnd()
        }
        throw ("Preflight failed for {0} physical channel(s). No channels were opened. {1}" -f
            $failures.Count, ($details -join ' | '))
    }

    # Every selector was checked against the same snapshot used by AddPhysicalChannel.
    $physicalChannelsByName = @{}
    foreach ($channelConfig in $Topology.ChannelConfigsByName.psbase.Values) {
        $physicalDevice = $channelConfig.PhysicalDevice
        $module = $BackendsByName[$physicalDevice.Backend]
        Write-Host ("[CHANNEL] Name={0} PhysicalDevice={1} DeviceLabel='{2}' ChannelLabel='{3}' Bitrate={4}" -f
            $channelConfig.Name, $physicalDevice.Name, $channelConfig.DeviceLabel,
            $channelConfig.ChannelLabel, $channelConfig.Bitrate)
        # A blank serial is safe only when the remaining filters match a unique channel.
        $physicalChannel = $module.AddPhysicalChannel(
            $channelConfig.Name, $channelConfig.DeviceLabel, $channelConfig.ChannelLabel,
            $physicalDevice.Serial, $channelConfig.Bitrate, $false
        )
        $channelInfo = $physicalChannel.ChannelInfo
        $serial = $channelInfo.Serial
        $physicalChannelsByName.Add($channelConfig.Name, $physicalChannel)
        Write-Host ("[DL] PhysicalChannel={0} DeviceLabel='{1}' ChannelLabel='{2}' Serial='{3}' ChannelId=0x{4:X}" -f
            $physicalChannel.Name, $channelInfo.DeviceLabel, $channelInfo.ChannelLabel, $serial, $channelInfo.Id)
    }
    return $physicalChannelsByName
}

<#
************************************************************************************************
* Function    : Register-EcuClient
* Description : Bind validated ECU profiles to open channels and record their resolved routes.
* Parameters  :
*   [I/O] PhysicalChannelsByName
*       Runtime channels indexed by physical channel alias.
*   [I] Snapshot
*       The same validated snapshot used for backend and physical channel registration.
*   [I/O] EcuRoutes
*       List of resolved CAN routes for the diagnostic report.
* Return      : Hashtable of EcuClient instances indexed by ECU name.
* Exceptions  : An invalid snapshot, missing runtime channel or native registration failure
*               stops setup.
************************************************************************************************
#>
function Register-EcuClient($PhysicalChannelsByName, $Snapshot, $EcuRoutes) {
    if ($Snapshot.Issues.Count) { throw 'Cannot register an invalid configuration.' }
    $clientsByName = @{}
    foreach ($client in $Snapshot.Clients) {
        $ecuSpec = $client.Spec
        $physicalChannel = $PhysicalChannelsByName[$client.Channel.Name]
        if (!$physicalChannel) { throw "Physical channel '$($client.Channel.Name)' was not opened." }
        $channelInfo = $physicalChannel.ChannelInfo
        $ecuConfig = New-EcuConfig -Parameters $client.Parameters
        # Check the selected channel and CAN IDs before creating the TP link.
        Write-Host ('[ECU] Name={0} PhysicalChannel={1} TX={2} RX={3} Functional={4}' -f
            $ecuSpec.Name, $physicalChannel.Name, $ecuSpec.Tx, $ecuSpec.Rx, $ecuSpec.Functional)
        # Show effective values after inheritance, including an explicit zero override.
        Write-Host ('[CONFIG] ECU={0} PduCapacity={1} KeepAlive={2} S3ClientMs={3} RequestTimeoutMs={4}' -f
            $ecuSpec.Name, $ecuConfig.Capacity, $ecuConfig.KeepAlive, $ecuConfig.Uds.S3Client,
            $ecuConfig.Uds.RequestTimeout)
        Write-Host ('[TP] ECU={0} NBsMs={1} NCrMs={2} BS={3} STmin=0x{4:X2} WftMax={5} Padding=0x{6:X2}' -f
            $ecuSpec.Name, $ecuConfig.Tp.NBs, $ecuConfig.Tp.NCr, $ecuConfig.BS,
            $ecuConfig.STmin, $ecuConfig.WftMax, $ecuConfig.Padding)
        $ecuClient = $physicalChannel.AddEcuClient($ecuSpec.Name, $ecuConfig)
        $clientsByName.Add($ecuSpec.Name, $ecuClient)
        $EcuRoutes.Add([ordered]@{
            Name = $ecuSpec.Name
            PhysicalChannel = $physicalChannel.Name
            PhysicalDevice = $client.Channel.PhysicalDevice.Name
            Backend = $physicalChannel.BackendName
            DeviceLabel = $channelInfo.DeviceLabel
            ChannelLabel = $channelInfo.ChannelLabel
            Serial = $channelInfo.Serial
            ChannelId = $channelInfo.Id
            Tx = $ecuSpec.Tx
            Rx = $ecuSpec.Rx
            Functional = $ecuSpec.Functional
        })
    }
    return $clientsByName
}

<#
************************************************************************************************
* Function    : Export-DiagnosticReport
* Description : Save the route snapshot, all transaction records and any failure message as
*               JSON.
* Parameters  :
*   [I] ReportPath
*       Destination JSON file.
*   [I] Mode
*       Run mode from the entry script.
*   [I] FailureMessage
*       Empty on success, otherwise the diagnostic or cleanup error.
*   [I] EcuRoutes
*       Resolved channel and CAN ID records.
*   [I] TransactionJournal
*       Final and partial transaction records.
*   [I] Enumeration
*       Backend, device and channel results collected before opening any port.
*   [I] WorkflowName
*       Canonical workflow name from the selected script.
*   [I] TargetNames
*       Names of intended targets, including those that could not be opened.
* Return      : None. No objects are written to the success stream.
* Exceptions  : File access or serialization errors are propagated.
************************************************************************************************
#>
function Export-DiagnosticReport($ReportPath, $Mode, $FailureMessage, $EcuRoutes, $TransactionJournal, $Enumeration, $WorkflowName, [string[]]$TargetNames) {
    [ordered]@{
        Mode = $Mode
        Workflow = $WorkflowName
        Targets = $TargetNames
        Error = $FailureMessage
        Enumeration = $Enumeration
        Routes = $EcuRoutes.ToArray()
        Requests = $TransactionJournal.ToArray()
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $ReportPath -Encoding UTF8
    Write-Host "[REPORT] $ReportPath"
}
