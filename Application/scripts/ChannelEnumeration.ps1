. (Join-Path $PSScriptRoot 'ChannelMatching.ps1')

<#
************************************************************************************************
* Function    : Get-PhysicalChannel
* Description : Scan each selected physical backend independently without starting TP or UDS.
* Parameters  :
*   [I] ProjectRoot
*       Directory containing DL and build.
*   [I] Configuration
*       Release or Debug library directory.
*   [I] ConfigDir
*       Directory containing optional physical device and channel profiles.
*   [I] LogDir
*       Directory for per-run trace files.
*   [I] NoFileLog
*       Skip the trace file and keep the console and success streams.
*   [I] Backend
*       Backend names in scan order.
*   [I] ControlCanType
*       ControlCAN board type, 3 or 4.
*   [I] ControlCanIndex
*       Zero-based ControlCAN board index.
*   [I] CompareExample
*       Run the standalone DL example after each scan.
*   [I] HostSource
*       Absolute path to DiagnosticHost.cs.
*   [I] EntryScript
*       Main script path for the trace banner.
* Return      : One object per enumerated channel, including aliases, backend, labels, serial, ID and
*               condition.
* Exceptions  : Unsupported host, stale assembly or one or more failed scans. Successful
*               records are emitted before reporting partial failure.
************************************************************************************************
#>
function Get-PhysicalChannel {
    param(
        [string]$ProjectRoot,
        [string]$Configuration,
        [string]$ConfigDir,
        [string]$LogDir,
        [string[]]$Backend,
        [int]$ControlCanType,
        [int]$ControlCanIndex,
        [switch]$CompareExample,
        [string]$HostSource,
        [string]$EntryScript,
        [switch]$NoFileLog
    )
    Write-Host ("[ENUMERATE] {0} | PID={1} | {2}-bit | {3}" -f $EntryScript, $PID,([IntPtr]::Size*8), $Configuration)
    $traceFile = $null
    if (!$NoFileLog) {
        # Create a separate log for this run. Console output remains available if file creation fails.
        try {
            $null = New-Item -ItemType Directory -Path $LogDir -Force
            $candidate = Join-Path $LogDir ('Enumerate-{0}-{1}.log' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'), $PID)
            # Resolve the PowerShell path to an absolute file system path for .NET before the log file exists.
            $traceFile = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($candidate))
            [IO.File]::WriteAllText($traceFile,"[ENUMERATE] $EntryScript  PID=$PID  $Configuration" + [Environment]::NewLine,[Text.Encoding]::UTF8)
            Write-Host "[LOG] $traceFile"
        } catch {
            $traceFile = $null
            Write-Host ("[LOG] Cannot write the log. Continuing on the console. {0}" -f $_.Exception.Message)
        }
    }

    try {
        # This project requires a four-byte pointer to load x86 DLLs. A 64-bit Windows installation can host this process.
        Write-EnumerationLog -TraceFile $traceFile -Text ("PowerShell {0} / {1}-bit" -f
            $PSVersionTable.PSVersion,([IntPtr]::Size*8))
        if ($env:OS -ne 'Windows_NT' -or [IntPtr]::Size -ne 4) { throw 'Run Enumerate in a fresh 32-bit Windows PowerShell process.' }

        # Aliases are optional. Invalid or missing profiles must never prevent a hardware scan.
        $topology = $null
        try {
            $topology = Import-CanTopology $ConfigDir
            Write-EnumerationLog -TraceFile $traceFile -Text ("[CONFIG] PhysicalDevices={0} PhysicalChannels={1}" -f
                $topology.PhysicalDevicesByName.psbase.Count, $topology.ChannelConfigsByName.psbase.Count)
        } catch {
            Write-EnumerationLog -TraceFile $traceFile -Text ("[CONFIG] Scanning without aliases. " + $_.Exception.Message)
        }
        # Preserve the requested scan order while removing repeated names regardless of case.
        $scanOrder = [ordered]@{}
        foreach ($requested in $Backend) {
            if (!$scanOrder.Contains($requested)) { $scanOrder.Add($requested, $true) }
        }
        Write-EnumerationLog -TraceFile $traceFile -Text ("[SCAN] Scanning " + ($scanOrder.Keys -join ', ') +
            '. Scan order is independent of hardware profiles.')
        # Add-Type compiles the C# source on first use. Later calls in this process reuse the loaded type.
        if (!('DiagnosticHost' -as [type])) {
            Write-EnumerationLog -TraceFile $traceFile -Text "[C#] Add-Type $HostSource"
            Add-Type -Path $HostSource -ErrorAction Stop
        } else { Write-EnumerationLog -TraceFile $traceFile -Text '[C#] Reusing the loaded DiagnosticHost type.' }
        # Reflection detects an older type missing the method. It cannot distinguish builds that both expose that method.
        if ($null -eq [DiagnosticHost+CanBackend].GetMethod('FindPhysicalChannels') -or
            $null -eq [DiagnosticHost].GetMethod('EnumeratePhysicalChannels') -or
            $null -eq [DiagnosticHost].GetMethod('AddBackend', [type[]]@([string], [string]))) {
            throw 'An older DiagnosticHost is loaded. Restart PowerShell after replacing DiagnosticHost.cs.'
        }
        $exampleExe = Join-Path $ProjectRoot "build/x86-tests/examples/$Configuration/dl_example.exe"
        $scans = [ordered]@{}
        # Wrap the script block as Action<string>. C# calls it synchronously on the scanning thread, outside vendor worker threads.
        $traceAction = [Action[string]] {
            param([string]$message)
            Write-EnumerationLog -TraceFile $traceFile -Text $message
        }

        # Load and release each backend independently. Normalize the spelling expected by the C# name checks.
        foreach ($requested in $scanOrder.Keys) {
            $backendName = switch ($requested) {
                'Peak' { 'Peak' }
                'Vector' { 'Vector' }
                'ControlCAN' { 'ControlCAN' }
                'Kvaser' { 'Kvaser' }
            }
            # The selected DL backend loads its vendor SDK.
            $backendPath = Join-Path $ProjectRoot "DL/export/x86/$Configuration/DL_$backendName.dll"
            Write-EnumerationLog -TraceFile $traceFile -Text "[$backendName] $backendPath"
            $failure = 'LOAD_FAILED'
            try {
                # Compare [DLL] size and timestamp against the desired build. The ABI query confirms the interface can be called.
                $backendDllFile = Get-Item -LiteralPath $backendPath -ErrorAction Stop
                Write-EnumerationLog -TraceFile $traceFile -Text ("[DLL] bytes={0}  modified={1:yyyy-MM-dd HH:mm:ss}" -f
                    $backendDllFile.Length, $backendDllFile.LastWriteTime)
                # Breakpoint A. Check $backendName, $backendDllFile.FullName and the ControlCAN type and index before the call.
                # Each call scans one backend through EnumeratePhysicalChannels -> CanBackend.ReadChannelSnapshot -> DL_EnumerateChannels.
                $failure = 'ENUMERATION_FAILED'
                $channels = [DiagnosticHost]::EnumeratePhysicalChannels(
                    $backendName, $backendDllFile.FullName, $ControlCanType, $ControlCanIndex, $traceAction
                )
                # Breakpoint B. Inspect $channels.Length, then $channels[0] if present. Exceptions transfer control directly to catch.
                $scans[$backendName] = New-BackendScan $backendName $channels
            } catch {
                # Preserve the error and continue to the next driver. Report all failures together.
                $reason = $_.Exception.GetBaseException()
                $detail = $reason.Message
                if ($reason.Data['EnumerationStatus']) { $failure = $reason.Data['EnumerationStatus'] }
                if ($reason -is [System.ComponentModel.Win32Exception]) {
                    $failure = 'LOAD_FAILED'
                    $detail += " (Win32 error = $($reason.NativeErrorCode))"
                }
                $scans[$backendName] = New-BackendScan $backendName $null $failure $detail
            }

            # Optional comparison. Run the same adapter in a separate process after the script's scan completes.
            # Reuse the same ControlCAN type and index to compare the same physical board.
            if ($CompareExample) {
                if ((Test-Path -LiteralPath $exampleExe -PathType Leaf) -and (Test-Path -LiteralPath $backendPath -PathType Leaf)) {
                    $exeArgs = @($backendPath)
                    if ($backendName -eq 'ControlCAN') { $exeArgs += @([string]$ControlCanType, [string]$ControlCanIndex) }
                    Write-EnumerationLog -TraceFile $traceFile -Text ("[EXAMPLE] $exampleExe " + ($exeArgs -join ' '))
                    try {
                        # Capture stdout and stderr, save the exit code immediately and restore the error policy in finally.
                        $savedPreference = $ErrorActionPreference
                        $ErrorActionPreference = 'Continue'
                        $lines = & $exampleExe @exeArgs 2>&1
                        $exitCode = $LASTEXITCODE
                        foreach ($exampleLine in $lines) { Write-EnumerationLog -TraceFile $traceFile -Text ("[EXAMPLE] " + [string]$exampleLine) }
                        Write-EnumerationLog -TraceFile $traceFile -Text "[EXAMPLE] exit=$exitCode"
                    } catch { Write-EnumerationLog -TraceFile $traceFile -Text ("[EXAMPLE] " + $_.Exception.Message) }
                    finally { $ErrorActionPreference = $savedPreference }
                } else { Write-EnumerationLog -TraceFile $traceFile -Text "[EXAMPLE] Skipped comparison. Check $exampleExe and $backendPath." }
            }
        }
        $report = Resolve-ChannelTopology $topology $scans
        Write-EnumerationSummary $report $traceFile
        $resultRows = [System.Collections.Generic.List[object]]::new()
        foreach ($scan in $scans.psbase.Values) {
            $backendName = $scan.Backend
            $channels = $scan.Channels
            $aliasesById = Get-ChannelAliasMap $report $scan
            foreach ($channelInfo in $channels) {
                $alias = $aliasesById[$channelInfo.Id]
                # Each row represents one port. ChannelLabel is the configuration label. ChannelId displays the backend's identifier in hex.
                $channelRow = [pscustomobject]@{
                    PhysicalChannel = $alias.PhysicalChannel
                    PhysicalDevice = $alias.PhysicalDevice
                    Backend = $backendName
                    DeviceLabel = $channelInfo.DeviceLabel
                    ChannelLabel = $channelInfo.ChannelLabel
                    Serial = $channelInfo.Serial
                    ChannelId = '0x{0:X}' -f $channelInfo.Id
                    Condition = $channelInfo.Condition
                }
                $resultRows.Add($channelRow)
                Write-EnumerationLog -TraceFile $traceFile -Text (
                    ("[CHANNEL] PhysicalChannel={0} PhysicalDevice={1} Backend={2} DeviceLabel='{3}' " +
                     "ChannelLabel='{4}' Serial='{5}' ChannelId={6} Condition={7}") -f
                    $channelRow.PhysicalChannel, $channelRow.PhysicalDevice, $backendName,
                    $channelRow.DeviceLabel, $channelRow.ChannelLabel, $channelRow.Serial,
                    $channelRow.ChannelId, $channelRow.Condition
                )
            }
        }
        $failedScans = $report.Summary.FailedBackends
        # [END] summarizes EnumeratePhysicalChannels only. Each [EXAMPLE] entry reports the separate process's exit code.
        Write-EnumerationLog -TraceFile $traceFile -Text ("[END] Channels={0} FailedBackends={1} Condition: 0=available 1=occupied 2=unknown" -f
            $resultRows.Count, $failedScans)
        # Emit successful records before reporting any failures so a missing SDK cannot hide other results.
        if ($resultRows.Count) { $resultRows.ToArray() }
        if ($failedScans -gt 0) { throw "Enumeration failed for $failedScans backend(s). Check the backend summary." }
    } catch {
        Write-EnumerationLog -TraceFile $traceFile -Text ('[ERROR] ' + $_.Exception.Message + ' | ' + $_.InvocationInfo.PositionMessage)
        throw
    }
}
