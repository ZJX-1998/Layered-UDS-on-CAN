<#
.SYNOPSIS
    Validate profiles, enumerate CAN channels or execute a named diagnostic workflow.
.DESCRIPTION
    Enumerate uses DL alone. Workflows share the same UDS, ISO-TP and DL host.
    From the project root, run Get-Help .\Application\UdsClient.ps1 -Full for the complete help.
.PARAMETER Mode
    Validate (default) checks profiles and workflow requirements without accessing hardware.
    Enumerate queries physical channels without sending UDS requests.
    Run requires an explicit workflow and uses physical hardware.
.PARAMETER Workflow
    Local workflow name without the Workflow.ps1 suffix.
    Omit this parameter in Validate to check all profiles without imposing workflow requirements.
.PARAMETER Ecu
    One ECU name or an array of names for a workflow with selectable targets. Fixed workflows reject overrides.
.PARAMETER Configuration
    Select previously built Release or Debug binaries. The default is Release. This parameter does not run CMake.
.PARAMETER ConfigDir
    Directory containing JSON profiles. Defaults to config beside the script. Enumerate scans the selected backends and uses available profiles for optional aliases.
.PARAMETER LogDir
    Defaults to logs beside the script. Enumerate writes text logs. Validate uses the console only. Run records routes and requests in a JSON report.
.PARAMETER NoFileLog
    Disable the Run JSON report and Enumerate text log, including log directory creation.
    Console output, errors, workflow progress and channel objects are unchanged. Overrides LogDir.
.PARAMETER ShowTransferData
    Show successful TransferData requests and responses on the console. The default shows failed
    exchanges and download progress. This switch is independent of NoFileLog and never filters the report.
.PARAMETER Backend
    Enumerate only. DL backends to scan. Accepts a name or array. The default order is Peak, Vector, ControlCAN. Select Kvaser explicitly when needed.
.PARAMETER ControlCanType
    ControlCAN type. Use 3 for USBCAN1 or 4 (default) for USBCAN2. Match the standalone example's arguments.
.PARAMETER ControlCanIndex
    Zero-based board index within the ControlCAN device type. Defaults to 0. Enumeration returns the channels on this board.
.PARAMETER CompareExample
    After each scan, run dl_example.exe separately with the same DL path and device selector when available.
.OUTPUTS
    Enumerate returns channel objects with PhysicalChannel, PhysicalDevice, Backend, DeviceLabel, ChannelLabel, Serial, ChannelId and Condition on the success stream.
    Validate prints its findings and raises a terminating error if any checks fail.
    Run normally saves a JSON report and prints its path. NoFileLog disables both.
    In Enumerate mode, each backend runs independently. If a backend fails, the script emits successful records before reporting the error.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Validate
    Check the device, physical channel and ECU profiles without opening a CAN channel.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak,Vector -CompareExample
    Compare PCAN and Vector results with the standalone example. Its records do not contribute to the script total.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Enumerate -Backend ControlCAN -ControlCanType 4 -ControlCanIndex 0
    Query the first USBCAN2 board. The legacy VCI API opens the board briefly, reads its information and closes it.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu TBOX
    Check the workflow definition, target, route and buffer size without loading any driver.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM,TBOX
    Read the VIN from two ECUs that support DID F190.
.EXAMPLE
    .\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM -NoFileLog
    Keep console output without creating a JSON file.
.NOTES
    Use 32-bit Windows PowerShell for physical hardware. Start a fresh process after editing the C# source.
    Console output and reports can contain full security exchanges and firmware data. Keep them private.
#>
[CmdletBinding()]
param(
    [ValidateSet('Enumerate','Validate','Run')][string]$Mode = 'Validate',
    [ValidateSet('Release','Debug')][string]$Configuration = 'Release',
    [string]$ConfigDir,
    [string]$LogDir,
    [ValidateSet('Peak','Vector','ControlCAN','Kvaser')][string[]]$Backend = @('Peak','Vector','ControlCAN'),
    [ValidateRange(3,4)][int]$ControlCanType = 4,
    [ValidateRange(0,16777215)][int]$ControlCanIndex = 0,
    [switch]$CompareExample,
    [ValidateNotNullOrEmpty()][string]$Workflow,
    [ValidateNotNullOrEmpty()][string[]]$Ecu,
    [switch]$NoFileLog,
    [switch]$ShowTransferData
)
# 1. Common settings and paths
# Catch undefined variables and missing properties early. Treat nonterminating errors as exceptions by default.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
# In Windows PowerShell 5.1, dot-sourcing can leave $PSScriptRoot empty while binding parameters.
# Resolve default directories in the script body and preserve any paths supplied by the caller.
if ([string]::IsNullOrWhiteSpace($ConfigDir)) {
    $ConfigDir = Join-Path $PSScriptRoot 'config'
}
if ([string]::IsNullOrWhiteSpace($LogDir)) {
    $LogDir = Join-Path $PSScriptRoot 'logs'
}
# $PSScriptRoot points to Application. Derive the project root from its parent so the terminal's working directory is irrelevant.
$projectRoot = Split-Path $PSScriptRoot -Parent
$hostSource = Join-Path $PSScriptRoot 'DiagnosticHost.cs'
if ($Mode -ne 'Enumerate' -and $PSBoundParameters.ContainsKey('Backend')) {
    throw 'Use -Backend only with -Mode Enumerate. Workflows select their required channels automatically.'
}

# 2. Share the profile parser between modes. Enumerate uses only DL and can scan without any profiles.
. (Join-Path $PSScriptRoot 'scripts/DiagnosticRegistration.ps1')
if ($Mode -eq 'Enumerate') {
    if ($Workflow -or $Ecu) { throw 'Enumerate does not accept -Workflow or -Ecu.' }
    . (Join-Path $PSScriptRoot 'scripts/ChannelEnumeration.ps1')
    $scanParameters = @{
        ProjectRoot = $projectRoot
        Configuration = $Configuration
        ConfigDir = $ConfigDir
        LogDir = $LogDir
        NoFileLog = $NoFileLog
        Backend = $Backend
        ControlCanType = $ControlCanType
        ControlCanIndex = $ControlCanIndex
        CompareExample = $CompareExample
        HostSource = $hostSource
        EntryScript = $PSCommandPath
    }
    Get-PhysicalChannel @scanParameters
    return
}

# 3. Validate profiles and optional managed firmware data before loading native libraries or hardware.
# Retain this exact snapshot through registration so files cannot change between validation and use.
Write-Host "[VALIDATE] ConfigDir=$ConfigDir"
$snapshot = Test-DiagnosticConfiguration $ConfigDir
$workflowInfo = $null
if ($Workflow) {
    . (Join-Path $PSScriptRoot 'scripts/WorkflowManager.ps1')
    try {
        $workflowInfo = Import-DiagnosticWorkflow (Join-Path $PSScriptRoot 'workflows') $Workflow
        $snapshot = Select-WorkflowConfiguration $snapshot $workflowInfo $Ecu
        if ($workflowInfo.Definition.ContainsKey('FlashPackage') -and !$snapshot.Issues.Count) {
            . (Join-Path $PSScriptRoot 'scripts/FileParser/FirmwareParser.ps1')
            . (Join-Path $PSScriptRoot 'scripts/Security/SecurityAccess.ps1')
            . (Join-Path $PSScriptRoot 'scripts/Flash/FlashTransfer.ps1')
            $workflowInfo.Resources = Import-FlashPackage -Root (Join-Path $PSScriptRoot 'packages') -Snapshot $snapshot -Definition $workflowInfo.Definition
        }
    } catch { $snapshot.Issues.Add($_.Exception.Message) }
} elseif ($Mode -eq 'Run') {
    $snapshot.Issues.Add('Run requires an explicit -Workflow name.')
} elseif ($Ecu) {
    $snapshot.Issues.Add('Specify -Workflow when validating selected ECUs.')
}
Assert-DiagnosticConfiguration $snapshot -ShowRoutes:($Mode -eq 'Validate')
if ($workflowInfo) {
    Write-Host ("[WORKFLOW] Name={0} Mode={1} Targets={2}" -f $workflowInfo.Name, $Mode, ($snapshot.TargetNames -join ','))
}
if ($Mode -eq 'Validate') { return }
$topology = $snapshot.Topology

# Run uses the x86 DLLs exported by each layer.
if ($env:OS -ne 'Windows_NT' -or [IntPtr]::Size -ne 4) {
    throw 'Select Windows PowerShell x86 (UDS) in VS Code. [IntPtr]::Size must be 4.'
}
$udsPath = Join-Path $projectRoot "UDS/export/x86/$Configuration/UDS.dll"
$tpPath = Join-Path $projectRoot "TP/export/x86/$Configuration/ISO_TP.dll"
if (!('DiagnosticHost' -as [type])) { Add-Type -Path $hostSource }
if ($null -eq [DiagnosticHost+CanBackend].GetMethod('FindPhysicalChannels') -or
    $null -eq [DiagnosticHost].GetMethod('AddBackend', [type[]]@([string], [string])) -or
    $null -eq [DiagnosticHost+EcuClient].GetMethod('SubmitRequestWithOptions') -or
    $null -eq [DiagnosticHost+EcuClient].GetMethod('SubmitRequest') -or
    $null -eq [DiagnosticHost+EcuClient].GetMethod('WaitForResult')) {
    throw 'An older DiagnosticHost is loaded. Restart PowerShell after replacing DiagnosticHost.cs.'
}

. (Join-Path $PSScriptRoot 'scripts/UdsDiagnostics.ps1')

# 4. Register backends, physical channels and clients. The host owns their native lifetimes.
# $transactionJournal stores request outcomes and replies. $ecuRoutes records the selected physical channels and diagnostic CAN IDs.
$transactionJournal = New-DiagnosticJournal -LatestBatchOnly:$NoFileLog -ShowTransferData:$ShowTransferData
$ecuRoutes = [System.Collections.Generic.List[object]]::new()
$reportPath = $null
$diagnosticHost = $null
$failureMessage = ''
$loadErrors = @{}
$enumeration = [ordered]@{}
try {
    # Resolve the supplier export before opening a CAN channel. No package DLL runs in Validate.
    if ($null -ne $workflowInfo.Resources) {
        $workflowInfo.Resources.Algorithm = [LayeredUds.SecurityAlgorithm]::new($workflowInfo.Resources.AlgorithmPath)
    }
    # The constructor checks UDS and TP versions and layouts before registering any backend.
    $udsFullPath = (Resolve-Path -LiteralPath $udsPath).Path
    $tpFullPath = (Resolve-Path -LiteralPath $tpPath).Path
    Write-Host "[UDS] Module=$udsFullPath"
    Write-Host "[TP] Module=$tpFullPath"
    $diagnosticHost = [DiagnosticHost]::new($udsFullPath, $tpFullPath)
    $backendsByName = Register-CanBackend $diagnosticHost $topology $projectRoot $Configuration $loadErrors
    if (!$NoFileLog) {
        # Create the report early so finally can save partial results if port setup or ECU registration fails.
        $null = New-Item -ItemType Directory -Force -Path $LogDir
        $reportPath = Join-Path $LogDir ('{0}-{1}-{2}.json' -f $Mode,(Get-Date -Format 'yyyyMMdd-HHmmss-fff'), $PID)
        $null = New-Item -ItemType File -Path $reportPath
    }
    $physicalChannelsByName = Register-PhysicalChannel $backendsByName $topology $loadErrors $enumeration
    $clientsByName = Register-EcuClient $physicalChannelsByName $snapshot $ecuRoutes

    # 5. Start the selected physical channels before submitting any diagnostic transactions.
    Write-Host "[START] PhysicalChannels=$($physicalChannelsByName.psbase.Count) ECUs=$($clientsByName.psbase.Count)"
    $diagnosticHost.Start()
    Write-Host '[START] All selected physical channels are running.'
    Invoke-DiagnosticWorkflow $workflowInfo $clientsByName $snapshot.TargetNames $transactionJournal
} catch {
    # Save the original message for the report and rethrow so the caller can detect the failure.
    $cause = $_.Exception
    if ($cause -is [System.Management.Automation.MethodInvocationException] -and $cause.InnerException) {
        $cause = $cause.InnerException
    }
    $failureMessage = $cause.Message
    Write-Host "[ERROR] $failureMessage" -ForegroundColor Red
    throw
} finally {
    # 6. Stop the protocol layers and save the report
    # Always attempt cleanup. $diagnosticHost stays null if the host constructor failed.
    try {
        try {
            if ($diagnosticHost) { $diagnosticHost.Dispose() }
        } finally {
            if ($null -ne $workflowInfo.Resources -and $null -ne $workflowInfo.Resources.Algorithm) {
                $workflowInfo.Resources.Algorithm.Dispose()
            }
        }
    } catch {
        # Append any shutdown error to the original failure to help identify retained native resources.
        $failureMessage += ' Shutdown: ' + $_.Exception.Message
        throw
    } finally {
        # The inner finally attempts to save routes, per-ECU transactions and error details even after shutdown fails.
        if ($reportPath -and (Test-Path -LiteralPath $reportPath)) {
            Export-DiagnosticReport $reportPath $Mode $failureMessage $ecuRoutes $transactionJournal $enumeration $workflowInfo.Name $snapshot.TargetNames
        }
    }
}
