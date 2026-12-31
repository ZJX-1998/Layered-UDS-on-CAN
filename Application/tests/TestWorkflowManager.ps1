<#
************************************************************************************************
* Function    : TestWorkflowManager.ps1
* Description : Exercise workflow discovery, offline route selection, metadata checks and
*               DID-specific response validation.
* Parameters  : None
* Return      : None. Prints PASS after all assertions.
* Exceptions  : Unexpected selection, missing preflight errors or an incorrect write response
*               fails the test.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$app = Split-Path $PSScriptRoot -Parent
. (Join-Path $app 'scripts/WorkflowManager.ps1')
. (Join-Path $app 'scripts/UdsDiagnostics.ps1')
$directory = Join-Path $app 'workflows'
$profiles = Join-Path $PSScriptRoot 'profiles'
$entry = Join-Path $app 'UdsClient.ps1'
$modeSet = (Get-Command $entry).Parameters['Mode'].Attributes |
    Where-Object { $_ -is [System.Management.Automation.ValidateSetAttribute] }
if (($modeSet.ValidValues -join ',') -ne 'Enumerate,Validate,Run') { throw 'Unexpected mode list.' }
$defaultOutput = @(& $entry -ConfigDir $profiles 6>&1)
if (($defaultOutput -join ' ') -notmatch 'VALIDATE.*PASS') { throw 'Expected offline validation by default.' }
$flexible = Import-DiagnosticWorkflow $directory 'Template'
$shared = Select-WorkflowConfiguration (Test-DiagnosticConfiguration $profiles) $flexible @('abs','BCM')
if ($shared.Issues.Count -or ($shared.TargetNames -join ',') -cne 'ABS,BCM' -or
    $shared.Topology.ChannelConfigsByName.psbase.Count -ne 1 -or $shared.Topology.PhysicalDevicesByName.psbase.Count -ne 1) {
    throw 'Shared routes must be registered only once and target order must be preserved.'
}
foreach ($case in @(
    @{ Args = @{ Mode='Run' }; Expected='explicit -Workflow' }
    @{ Args = @{ Mode='Validate'; Workflow='Unknown' }; Expected='Available workflows' }
    @{ Args = @{ Mode='Validate'; Workflow='../Template' }; Expected='workflow name' }
    @{ Args = @{ Mode='Validate'; Workflow='Template' }; Expected='requires -Ecu' }
    @{ Args = @{ Mode='Validate'; Workflow='Template'; Ecu=@('BCM','bcm') }; Expected='Duplicate workflow target' }
    @{ Args = @{ Mode='Validate'; Workflow='Template'; Ecu='Missing' }; Expected='Missing diagnostic target' }
    @{ Args = @{ Mode='Validate'; Ecu='BCM' }; Expected='Specify -Workflow' }
)) {
    $arguments = $case.Args
    $messages = [System.Collections.Generic.List[string]]::new()
    $errorText = ''
    try { & $entry @arguments -ConfigDir $profiles 6>&1 | ForEach-Object { $messages.Add([string]$_) } }
    catch { $errorText = $_.Exception.Message }
    if ($errorText -notlike 'Validation failed*' -or !($messages -join ' ').Contains($case.Expected)) {
        throw "Expected $($case.Expected). $errorText $messages"
    }
}
if ('DiagnosticHost' -as [type]) { throw 'Offline preflight loaded the native host.' }

# Check fixed dependencies and a compact TBOX profile.
$temporary = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $temporary
try {
    $fixedSource = @'
$WorkflowDefinition = @{ RequiredEcus = @('ICM','TBOX'); MinimumPduCapacity = 12 }
function Invoke-PairWorkflow($Clients, [string[]]$EcuNames, $Journal) {
    $Journal.Add($EcuNames -join ',')
}
'@
    $fixedSource | Set-Content (Join-Path $temporary 'PairWorkflow.ps1') -Encoding UTF8
    $fixed = Import-DiagnosticWorkflow $temporary 'Pair'
    $pair = Select-WorkflowConfiguration (Test-DiagnosticConfiguration $profiles) $fixed @()
    if ($pair.Issues.Count -or ($pair.TargetNames -join ',') -cne 'ICM,TBOX') { throw 'Fixed target selection failed.' }
    $journal = [System.Collections.Generic.List[object]]::new()
    Invoke-DiagnosticWorkflow $fixed @{} $pair.TargetNames $journal
    if ($journal.Count -ne 1 -or $journal[0] -cne 'ICM,TBOX') { throw 'Dispatch argument mismatch.' }
    $override = Select-WorkflowConfiguration (Test-DiagnosticConfiguration $profiles) $fixed @('BCM')
    if (($override.Issues -join ' ') -notlike '*fixed targets*') { throw 'Accepted a fixed target override.' }

    $profile = Import-UdsProfile $profiles 'ecus'
    $profile.Clients = @($profile.Clients[2])
    $profile.Defaults.PduCapacity = 8
    $profile | ConvertTo-Json -Depth 12 | Set-Content (Join-Path $temporary 'ecus.json') -Encoding UTF8
    foreach ($file in 'physical_channels','physical_devices') {
        $items = @(Import-UdsProfile $profiles $file)
        ConvertTo-Json -InputObject @($items[1]) | Set-Content (Join-Path $temporary "$file.json") -Encoding UTF8
    }
    & $entry -Mode Validate -ConfigDir $temporary
    $selected = Select-WorkflowConfiguration (Test-DiagnosticConfiguration $temporary) $fixed @()
    $issues = $selected.Issues -join ' '
    if (!$issues.Contains('Missing diagnostic target ICM') -or !$issues.Contains('PduCapacity >= 12')) {
        throw 'Incomplete dependency or capacity checks.'
    }
    $selected = Select-WorkflowConfiguration (Test-DiagnosticConfiguration $temporary) $flexible @('TBOX')
    if (($selected.Issues -join ' ') -notlike '*PduCapacity >= 20*') { throw 'VIN capacity check is missing.' }

    # A top-level command must be rejected before it could execute.
    $invalidPath = Join-Path $temporary 'BrokenWorkflow.ps1'
    $badSource = Get-Content (Join-Path $directory 'TemplateWorkflow.ps1') -Raw -Encoding UTF8
    foreach ($source in $badSource, ("throw 'Unexpected execution'" + [Environment]::NewLine + $badSource)) {
        $source | Set-Content -LiteralPath $invalidPath -Encoding UTF8
        $failure = ''
        try { $null = Import-DiagnosticWorkflow $temporary 'Broken' } catch { $failure = $_.Exception.Message }
        if (!$failure -or $failure -eq 'Unexpected execution') { throw 'Invalid workflow was not rejected safely.' }
    }
} finally {
    Remove-Item -LiteralPath $temporary -Recurse -Force
}

# Exercise the generic write response check for an arbitrary DID.
$fake = [pscustomobject]@{ Bytes = [byte[]](0x6E,0x12,0x34) }
$fake | Add-Member ScriptMethod SubmitRequest { return 1 }
$fake | Add-Member ScriptMethod WaitForResult {
    return [pscustomobject]@{
        Success = $true
        Bytes = $this.Bytes
        Message = 'Fixture'
        Info = [pscustomobject]@{ Status=0; Nrc=0; Pending=0; TransportStatus=0; ElapsedUs=1 }
    }
}
$journal = [System.Collections.Generic.List[object]]::new()
foreach ($payload in @(@(0x6E,0x12,0x34),@(0x6E,0x12,0x35),@(0x6E,0x12,0x34,0))) {
    $fake.Bytes = [byte[]]$payload
    $reply = Invoke-UdsBatch @{ Demo=$fake } @('Demo') ([byte[]](0x2E,0x12,0x34,0xAA)) 2 $journal
    if ($journal.Count -eq 1) {
        if ($reply.Demo.State -ne 'Positive') { throw 'Valid 6E response was rejected.' }
    } elseif ($reply.Demo.State -ne 'Unconfirmed' -or $reply.Demo.Detail -ne 'Expected exactly 6E 12 34.') {
        throw 'Unexpected DID validation result.'
    }
}
Write-Host 'PASS workflow selection, offline guards, capacity and write echo checks'
