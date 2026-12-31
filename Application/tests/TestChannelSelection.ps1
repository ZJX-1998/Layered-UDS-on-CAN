<#
************************************************************************************************
* Function    : TestChannelSelection.ps1
* Description : Test the production channel resolver and public method names without opening
*               any driver.
* Parameters  : None
* Return      : None. Prints PASS after all checks.
* Exceptions  : An assertion fails or the host assembly is out of date.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$appDir = Split-Path -Parent $PSScriptRoot
if (!('DiagnosticHost' -as [type])) {
    Add-Type -Path (Join-Path $appDir 'DiagnosticHost.cs')
}
if ($null -eq [DiagnosticHost].GetMethod('AddBackend', [type[]]@([string], [string])) -or
    $null -eq [DiagnosticHost+CanBackend].GetMethod('ResolvePhysicalChannel')) {
    throw 'An older DiagnosticHost is loaded. Start a fresh PowerShell process.'
}
$overloads = @([DiagnosticHost+CanBackend].GetMethods() | Where-Object { $_.Name -eq 'AddPhysicalChannel' })
$lengths = @($overloads | ForEach-Object { $_.GetParameters().Length })
if ($lengths -notcontains 5 -or $lengths -notcontains 6) { throw 'Missing AddPhysicalChannel overload.' }

foreach ($methodName in 'SubmitRequest', 'WaitForResult', 'ExecuteRequest') {
    if ($null -eq [DiagnosticHost+EcuClient].GetMethod($methodName)) { throw "Missing EcuClient.$methodName" }
}
if (![DiagnosticHost].GetMethod('EnumeratePhysicalChannels') -or
    ![DiagnosticHost].GetMethod('GetEcuClient') -or
    ![DiagnosticHost+PhysicalChannel].GetMethod('AddEcuClient') -or
    ![DiagnosticHost+PhysicalChannel].GetField('ChannelInfo') -or
    ![DiagnosticHost+EcuClient].GetField('PhysicalChannel') -or
    ![DiagnosticHost+CanBackend].GetMethod('EnumerateChannels')) {
    throw 'Missing channel or client method.'
}

<#
************************************************************************************************
* Function    : New-TestChannel
* Description : Build an offline enumeration record.
* Parameters  :
*   [I] Id
*       Backend channel ID.
*   [I] DeviceLabel
*       The device label from enumeration.
*   [I] ChannelLabel
*       The channel label from enumeration.
*   [I] Serial
*       Hardware serial string.
* Return      : A synthetic DlChannel record.
************************************************************************************************
#>
function New-TestChannel([uint64]$Id, [string]$DeviceLabel, [string]$ChannelLabel, [string]$Serial) {
    $channelInfo = [DiagnosticHost+DlChannel]::new()
    $channelInfo.Id = $Id
    $channelInfo.DeviceLabel = $DeviceLabel
    $channelInfo.ChannelLabel = $ChannelLabel
    $channelInfo.Serial = $Serial
    return $channelInfo
}

<#
************************************************************************************************
* Function    : Assert-ChannelMatch
* Description : Verify a unique selection by native channel ID.
* Parameters  :
*   [I] Ports
*       Candidate records.
*   [I] DeviceLabel
*       The device label from enumeration.
*   [I] ChannelLabel
*       The channel label from enumeration.
*   [I] Serial
*       Hardware serial string.
*   [I] ExpectedId
*       Required channel ID.
* Return      : None. No objects are written to the success stream.
* Exceptions  : The selected ID differs or channel selection fails.
************************************************************************************************
#>
function Assert-ChannelMatch($Ports, [string]$DeviceLabel, [string]$ChannelLabel, [string]$Serial, [uint64]$ExpectedId) {
    $channelInfo = [DiagnosticHost+CanBackend]::ResolvePhysicalChannel($Ports, $DeviceLabel, $ChannelLabel, $Serial)
    if ($channelInfo.Id -ne $ExpectedId) { throw "Expected ID $ExpectedId but selected $($channelInfo.Id)." }
    Write-Host "PASS  $DeviceLabel / $ChannelLabel / $Serial -> $ExpectedId"
}

<#
************************************************************************************************
* Function    : Assert-ChannelRejected
* Description : Verify rejection of an empty or ambiguous match.
* Parameters  :
*   [I] Ports
*       Candidate records.
*   [I] DeviceLabel
*       The device label from enumeration.
*   [I] ChannelLabel
*       The channel label from enumeration.
*   [I] Serial
*       Hardware serial string.
*   [I] ExpectedCount
*       Number of matching channels before rejection.
* Return      : None. No objects are written to the success stream.
* Exceptions  : The selector accepts the input or reports an unexpected count.
************************************************************************************************
#>
function Assert-ChannelRejected($Ports, [string]$DeviceLabel, [string]$ChannelLabel, [string]$Serial, [int]$ExpectedCount) {
    try {
        $null = [DiagnosticHost+CanBackend]::ResolvePhysicalChannel($Ports, $DeviceLabel, $ChannelLabel, $Serial)
    } catch {
        $cause = $_.Exception.GetBaseException()
        if ($cause.Message -notlike "*matched $ExpectedCount ports*") { throw }
        Write-Host "PASS  rejected $ExpectedCount matches"
        return
    }
    throw "Unexpected match for $DeviceLabel / $ChannelLabel / $Serial"
}
# Enumerate the second device first so a first-match implementation will fail.
$firstCan1 = New-TestChannel 1 'Mock Vector' 'CAN 1' '123001'
$secondCan1 = New-TestChannel 2 'Mock Vector' 'CAN 1' '123002'
$firstCan2 = New-TestChannel 4 'Mock Vector' 'CAN 2' '123001'
$otherModel = New-TestChannel 8 'Mock Vector B' 'CAN 1' '123003'
$sameLabels = [DiagnosticHost+DlChannel[]]@($secondCan1, $firstCan1, $firstCan2)
$differentLabels = [DiagnosticHost+DlChannel[]]@($otherModel, $firstCan1)
. (Join-Path $appDir 'scripts/DiagnosticRegistration.ps1')
$topology = Import-CanTopology (Join-Path $PSScriptRoot 'dual_vector')
$firstChannelConfig = $topology.ChannelConfigsByName['First']
$secondChannelConfig = $topology.ChannelConfigsByName['Second']
Assert-ChannelMatch $sameLabels $firstChannelConfig.DeviceLabel $firstChannelConfig.ChannelLabel $firstChannelConfig.PhysicalDevice.Serial 1
Assert-ChannelMatch $sameLabels $secondChannelConfig.DeviceLabel $secondChannelConfig.ChannelLabel $secondChannelConfig.PhysicalDevice.Serial 2
Assert-ChannelMatch $differentLabels 'Mock Vector B' 'CAN 1' '' 8
Assert-ChannelMatch $differentLabels 'mock vector' 'can 1' '' 1
Assert-ChannelMatch $sameLabels '' 'CAN 1' '123002' 2
Assert-ChannelMatch $sameLabels '' 'CAN 2' '' 4
Assert-ChannelRejected $sameLabels 'Mock Vector' 'CAN 1' '' 2
Assert-ChannelRejected $sameLabels '' 'CAN 1' '' 2
Assert-ChannelRejected $sameLabels 'Wrong model' 'CAN 1' '123001' 0
Assert-ChannelRejected $sameLabels 'Mock Vector' 'CAN 1' '999999' 0
Assert-ChannelRejected $sameLabels 'Mock Vector' 'CAN 2' '123002' 0
. (Join-Path $appDir 'scripts/ChannelEnumeration.ps1')
# Both CAN 1 ports have identical labels. The unconfigured CAN 2 still belongs to Adapter_A.
$scan = New-BackendScan 'Vector' $sameLabels
$scans = [ordered]@{ Vector = $scan }
$report = Resolve-ChannelTopology $topology $scans
$aliases = Get-ChannelAliasMap $report $scan
if ($aliases[[uint64]1].PhysicalChannel -ne 'First' -or $aliases[[uint64]2].PhysicalDevice -ne 'Adapter_B' -or
    $aliases[[uint64]4].PhysicalChannel -or $aliases[[uint64]4].PhysicalDevice -ne 'Adapter_A') {
    throw 'Device and channel aliases must be matched independently.'
}
$firstChannelConfig.PhysicalDevice.Serial = ''
$report = Resolve-ChannelTopology $topology $scans
$aliases = Get-ChannelAliasMap $report $scan
if ($aliases[[uint64]1].PhysicalChannel -or $report.Channels[0].Status -ne 'AMBIGUOUS') {
    throw 'Ambiguous selection must not assign a channel alias.'
}
$firstChannelConfig.PhysicalDevice.Serial = '123002'
$report = Resolve-ChannelTopology $topology $scans
$aliases = Get-ChannelAliasMap $report $scan
if ($aliases[[uint64]2].PhysicalChannel -or $aliases[[uint64]2].PhysicalDevice -or
    $report.Summary.MatchedChannels -ne 0 -or $report.Channels[0].Status -ne 'DUPLICATE_PORT') {
    throw 'Conflicting aliases must remain blank.'
}
$firstChannelConfig.PhysicalDevice.Serial = '0123001'
$report = Resolve-ChannelTopology $topology $scans
if ($report.Devices[0].Status -ne 'NOT_FOUND' -or $report.Channels[1].Status -ne 'MATCHED') {
    throw 'Serial matching must preserve leading zeros and continue after missing devices.'
}
$firstChannelConfig.PhysicalDevice.Serial = '123001'
$firstChannelConfig.ChannelLabel = 'CAN 9'
$report = Resolve-ChannelTopology $topology $scans
if ($report.Devices[0].Status -ne 'FOUND' -or $report.Channels[0].Status -ne 'NOT_FOUND') {
    throw 'A missing port must not hide a detected device.'
}
$report = Resolve-ChannelTopology $topology ([ordered]@{Peak = (New-BackendScan 'Peak' @())})
if ($report.Summary.SkippedChannels -ne 2 -or $report.Summary.MissingChannels -ne 0) {
    throw 'A backend filter must not report excluded channels as missing.'
}
Write-Host 'PASS  all offline channel selection checks'
