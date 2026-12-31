<#
************************************************************************************************
* Function    : Write-EnumerationLog
* Description : Timestamp a scan message and mirror it to the console and optional trace file.
* Parameters  :
*   [I] Text
*       One message from PowerShell or the synchronous C# trace callback.
*   [I] TraceFile
*       Absolute log path. Empty disables file output.
* Return      : None. No objects are written to the success stream.
* Notes       : File errors are reported on the console so enumeration can continue.
************************************************************************************************
#>
function Write-EnumerationLog([string]$Text, [string]$TraceFile) {
    $entryText = ('{0}  {1}' -f (Get-Date -Format 'HH:mm:ss.fff'), $Text)
    Write-Host $entryText
    if ($TraceFile) {
        try { [IO.File]::AppendAllText($TraceFile, $entryText + [Environment]::NewLine,[Text.Encoding]::UTF8) }
        catch { Write-Host ('[LOG] ' + $_.Exception.Message) }
    }
}

<#
************************************************************************************************
* Function    : New-BackendScan
* Description : Record one backend result, including empty snapshots and failures.
* Parameters  :
*   [I] BackendName
*       Canonical driver name.
*   [I] Channels
*       Managed channel array, or null after an error.
*   [I] Failure
*       Failure category. Leave empty for a completed scan.
*   [I] Reason
*       Native error or loader details.
* Return      : Scan record with a stable channel collection and status.
************************************************************************************************
#>
function New-BackendScan([string]$BackendName, $Channels, [string]$Failure, [string]$Reason) {
    if ($null -eq $Channels) { $Channels = @() }
    $status = if ($Failure) { $Failure } elseif ($Channels.Length) { 'OK' } else { 'NO_CHANNELS' }
    return [pscustomobject]@{
        Backend = $BackendName
        Channels = $Channels
        Status = $status
        Error = $Reason
    }
}

<#
************************************************************************************************
* Function    : Resolve-PhysicalDevice
* Description : Determine adapter presence independently of any one channel label.
* Parameters  :
*   [I] Device
*       Validated physical device alias, backend and optional serial.
*   [I] Scans
*       Backend snapshots for this run.
*   [I/O] ChannelRows
*       Channel outcomes. Reject selectors that bind one alias to different serials.
* Return      : A device summary row with its configured or inferred serial, requirement flag
*               and status.
* Notes       : An empty configured serial requires a unique port match. A missing label alone
*               does not prove that an adapter is absent.
************************************************************************************************
#>
function Resolve-PhysicalDevice($Device, $Scans, $ChannelRows) {
    $scan = $Scans[$Device.Backend]
    $children = @($ChannelRows | Where-Object { $_.PhysicalDevice -eq $Device.Name })
    $selected = @($children | Where-Object { $_.ChannelId })
    $status = 'NOT_SCANNED'
    $serial = $Device.Serial
    if ($scan) {
        $status = $scan.Status
        if ($status -eq 'OK') {
            if ($serial) {
                $found = @($scan.Channels | Where-Object { [string]::Equals($_.Serial, $serial, [StringComparison]::Ordinal) })
                $status = if ($found.Count) { 'FOUND' } else { 'NOT_FOUND' }
            } elseif ($selected.Count) {
                $status = 'FOUND'
                foreach ($selection in $selected) {
                    if (!$selection.Serial) { continue }
                    if ($serial -and ![string]::Equals($serial, $selection.Serial, [StringComparison]::Ordinal)) {
                        $status = 'AMBIGUOUS'
                        $serial = ''
                        foreach ($item in $selected) {
                            $item.Status = 'AMBIGUOUS'
                            $item.Detail = 'One device resolved to different serials. Set Serial explicitly.'
                        }
                        break
                    }
                    $serial = $selection.Serial
                }
            } elseif ($children.Count -and $children.Status -contains 'AMBIGUOUS') { $status = 'AMBIGUOUS' }
            else { $status = 'UNVERIFIED' }
        }
    }
    return [pscustomobject]@{
        PhysicalDevice = $Device.Name
        Backend = $Device.Backend
        Serial = $serial
        Required = ($children.Count -gt 0)
        Status = $status
    }
}

<#
************************************************************************************************
* Function    : Resolve-ChannelTopology
* Description : Match all configured channels and devices against the completed scans without
*               opening a port.
* Parameters  :
*   [I] Topology
*       Optional validated device and channel indexes. Null disables aliases.
*   [I] Scans
*       Ordered dictionary of backend snapshots indexed by canonical name.
* Return      : Report containing backend, device, channel and total records. No driver handles
*               are retained.
* Notes       : Serial comparisons are ordinal. Multiple ports on the same serial can carry
*               different device labels.
************************************************************************************************
#>
function Resolve-ChannelTopology($Topology, $Scans) {
    $backendRows = [System.Collections.Generic.List[object]]::new()
    $deviceRows = [System.Collections.Generic.List[object]]::new()
    $channelRows = [System.Collections.Generic.List[object]]::new()
    $portCounts = @{}
    $detected = 0
    foreach ($scan in $Scans.psbase.Values) {
        $backendRows.Add([pscustomobject]@{
            Backend = $scan.Backend
            Channels = $scan.Channels.Length
            Status = $scan.Status
            Error = $scan.Error
        })
        $detected += $scan.Channels.Length
        foreach ($port in $scan.Channels) {
            $key = '{0}/0x{1:X}' -f $scan.Backend, $port.Id
            $portCounts[$key]++
        }
    }

    $assigned = @{}
    if ($null -ne $Topology) {
        foreach ($config in $Topology.ChannelConfigsByName.psbase.Values) {
            $device = $config.PhysicalDevice
            $scan = $Scans[$device.Backend]
            $row = [pscustomobject]@{
                PhysicalChannel = $config.Name
                PhysicalDevice = $device.Name
                Backend = $device.Backend
                DeviceLabel = $config.DeviceLabel
                ChannelLabel = $config.ChannelLabel
                Serial = $device.Serial
                ChannelId = ''
                Status = 'NOT_SCANNED'
                Detail = ''
            }
            $channelRows.Add($row)
            if (!$scan) { continue }
            if ($scan.Status -ne 'OK') { $row.Status = $scan.Status; continue }
            $candidates = [DiagnosticHost+CanBackend]::FindPhysicalChannels(
                $scan.Channels, $config.DeviceLabel, $config.ChannelLabel, $device.Serial)
            if ($candidates.Length -ne 1) {
                $row.Status = if ($candidates.Length) { 'AMBIGUOUS' } else { 'NOT_FOUND' }
                $row.Detail = "Selector matched $($candidates.Length) ports."
                continue
            }
            $port = $candidates[0]
            $row.Serial = $port.Serial
            $row.ChannelId = '0x{0:X}' -f $port.Id
            $row.Status = 'MATCHED'
            $key = "$($row.Backend)/$($row.ChannelId)"
            if ($portCounts[$key] -gt 1) {
                $row.Status = 'AMBIGUOUS'
                $row.Detail = 'The backend returned duplicate channel IDs.'
            } elseif ($assigned.ContainsKey($key)) {
                # Invalidate every owner, including the first, even if three aliases collide.
                $previous = $assigned[$key]
                $previous.Status = $row.Status = 'DUPLICATE_PORT'
                $previous.Detail = $row.Detail = 'Multiple physical channels select this port.'
            } else { $assigned[$key] = $row }
        }

        # Match all devices, including spares and adapters with unconfigured ports.
        foreach ($device in ($Topology.PhysicalDevicesByName.psbase.Values | Sort-Object Name)) {
            $deviceRows.Add((Resolve-PhysicalDevice $device $Scans $channelRows))
        }

        # Apply the same multi-adapter guard as CanBackend.AddPhysicalChannel before opening anything.
        foreach ($row in $channelRows) {
            if (!$row.ChannelId) { continue }
            $config = $Topology.ChannelConfigsByName[$row.PhysicalChannel]
            if ($config.DeviceLabel -or $config.PhysicalDevice.Serial) { continue }
            foreach ($other in $channelRows) {
                if ($other.Backend -ne $row.Backend -or !$other.ChannelId -or $other -eq $row) { continue }
                if (!$row.Serial -or ![string]::Equals($row.Serial, $other.Serial, [StringComparison]::Ordinal)) {
                    if ($row.Status -eq 'MATCHED') {
                        $row.Status = 'AMBIGUOUS'
                        $row.Detail = 'Cannot verify a shared device. Set DeviceLabel or Serial.'
                    }
                    break
                }
            }
        }
    }
    $matched = @($channelRows | Where-Object { $_.Status -eq 'MATCHED' }).Count
    $skipped = @($channelRows | Where-Object { $_.Status -eq 'NOT_SCANNED' }).Count
    return [pscustomobject]@{
        Backends = $backendRows.ToArray()
        Devices = $deviceRows.ToArray()
        Channels = $channelRows.ToArray()
        Summary = [pscustomobject]@{
            DetectedChannels = $detected
            FailedBackends = @($backendRows | Where-Object { $_.Status -like '*_FAILED' }).Count
            ConfiguredDevices = $deviceRows.Count
            MatchedDevices = @($deviceRows | Where-Object { $_.Status -eq 'FOUND' }).Count
            ConfiguredChannels = $channelRows.Count
            MatchedChannels = $matched
            MissingChannels = @($channelRows | Where-Object { $_.Status -in 'NO_CHANNELS','NOT_FOUND' }).Count
            UnresolvedChannels = $channelRows.Count - $matched - $skipped
            SkippedChannels = $skipped
        }
    }
}

<#
************************************************************************************************
* Function    : Write-EnumerationSummary
* Description : Print one complete report after all selected backends have been scanned.
* Parameters  :
*   [I] Report
*       Completed result from Resolve-ChannelTopology.
*   [I] TraceFile
*       Optional path for the enumeration log.
* Return      : None. Channel objects remain separate from the console output.
************************************************************************************************
#>
function Write-EnumerationSummary($Report, [string]$TraceFile) {
    foreach ($section in 'Backends','Devices','Channels','Summary') {
        $heading = switch ($section) {
            'Backends' { 'BACKEND SUMMARY' }
            'Devices' { 'PHYSICAL DEVICE SUMMARY' }
            'Channels' { 'PHYSICAL CHANNEL SUMMARY' }
            'Summary' { 'SUMMARY' }
        }
        Write-EnumerationLog "[$heading]" $TraceFile
        foreach ($row in $Report.$section) {
            $fields = foreach ($property in $row.PSObject.Properties) {
                $value = [string]$property.Value
                if (!$value -and $property.Name -in 'Error','Detail','ChannelId') { continue }
                if (!$value -or $value -match '\s') { $value = "'$value'" }
                "$($property.Name)=$value"
            }
            Write-EnumerationLog ($fields -join ' ') $TraceFile
        }
    }
}

<#
************************************************************************************************
* Function    : Get-ChannelAliasMap
* Description : Resolve display aliases for raw ports without hiding unmatched channels.
* Parameters  :
*   [I] Report
*       Completed device and channel matching report.
*   [I] Scan
*       Single backend snapshot containing the raw channel records.
* Return      : Hashtable keyed by the native channel ID, with independent device and channel
*               names.
************************************************************************************************
#>
function Get-ChannelAliasMap($Report, $Scan) {
    $aliases = @{}
    foreach ($port in $Scan.Channels) {
        # Repeated native IDs cannot carry a reliable alias, even if the labels differ.
        if ($aliases.ContainsKey($port.Id)) {
            $aliases[$port.Id] = [pscustomobject]@{ PhysicalDevice = ''; PhysicalChannel = '' }
            continue
        }
        $channelId = '0x{0:X}' -f $port.Id
        $channels = @($Report.Channels | Where-Object {
            $_.Backend -eq $Scan.Backend -and $_.ChannelId -eq $channelId -and $_.Status -eq 'MATCHED'
        })
        $devices = @($Report.Devices | Where-Object {
            $_.Backend -eq $Scan.Backend -and $_.Status -eq 'FOUND' -and $port.Serial -and
                [string]::Equals($_.Serial, $port.Serial, [StringComparison]::Ordinal)
        })
        $aliases[$port.Id] = [pscustomobject]@{
            PhysicalDevice = if ($channels.Count -eq 1) { $channels[0].PhysicalDevice }
                elseif ($devices.Count -eq 1) { $devices[0].PhysicalDevice } else { '' }
            PhysicalChannel = if ($channels.Count -eq 1) { $channels[0].PhysicalChannel } else { '' }
        }
    }
    return $aliases
}
