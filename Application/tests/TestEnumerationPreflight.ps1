<#
************************************************************************************************
* Function    : TestEnumerationPreflight.ps1
* Description : Verify independent scans and the all-channel startup gate using in-memory
*               backend probes.
* Parameters  : None
* Return      : None. Prints PASS once all preflight checks succeed.
* Exceptions  : An unexpected scan, open, failure or report stops the test.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$appDir = Split-Path -Parent $PSScriptRoot
Add-Type -Path (Join-Path $appDir 'DiagnosticHost.cs')
. (Join-Path $appDir 'scripts/DiagnosticRegistration.ps1')
$profiles = Join-Path $PSScriptRoot 'profiles'

<#
************************************************************************************************
* Function    : New-ScanProbe
* Description : Count backend calls and check scan results without loading a driver.
* Parameters  :
*   [I] Behavior
*       Requested scan outcome. Use OK, NO_CHANNELS or ENUMERATION_FAILED.
* Return      : Probe object with call counters and synthetic Vector ports.
************************************************************************************************
#>
function New-ScanProbe([string]$Behavior) {
    $probe = [pscustomobject]@{ Behavior = $Behavior; Scans = 0; Opens = 0 }
    $probe | Add-Member ScriptMethod EnumerateChannels {
        $this.Scans++
        if ($this.Behavior -eq 'ENUMERATION_FAILED') { throw 'Injected scan failure.' }
        if ($this.Behavior -eq 'NO_CHANNELS') { return ,([DiagnosticHost+DlChannel[]]@()) }
        $ports = foreach ($number in 100,101,102) {
            $port = [DiagnosticHost+DlChannel]::new()
            $port.Id = $number - 99
            $port.DeviceLabel = 'Adapter A'
            $port.ChannelLabel = 'CAN 1'
            $port.Serial = [string]$number
            $port
        }
        return ,([DiagnosticHost+DlChannel[]]$ports)
    }
    $probe | Add-Member ScriptMethod AddPhysicalChannel {
        $this.Opens++
        throw 'The preflight gate was bypassed.'
    }
    return $probe
}

foreach ($case in 'LOAD_FAILED','ENUMERATION_FAILED','NO_CHANNELS','NOT_FOUND','DUPLICATE_PORT','AMBIGUOUS') {
    $topology = Import-CanTopology $profiles
    $devices = $topology.PhysicalDevicesByName
    $channels = $topology.ChannelConfigsByName
    $modules = @{ Vector = (New-ScanProbe 'OK') }
    $loadErrors = @{}
    $result = @{}
    $expected = "$case,MATCHED,MATCHED"
    if ($case -in 'LOAD_FAILED','ENUMERATION_FAILED','NO_CHANNELS') {
        $devices.Vector_A.Backend = 'Peak'
        if ($case -eq 'LOAD_FAILED') { $loadErrors.Peak = 'Injected load failure.' }
        else { $modules.Peak = New-ScanProbe $case }
    } elseif ($case -eq 'NOT_FOUND') {
        # A missing device and a bad label must both be reported even after a valid first port.
        $devices.Vector_B.Serial = '999'
        $channels.Vector3.ChannelLabel = 'CAN 9'
        $expected = 'MATCHED,NOT_FOUND,NOT_FOUND'
    } elseif ($case -eq 'DUPLICATE_PORT') {
        $channels.Vector2.DeviceLabel = ''
        $devices.Vector_B.Serial = '100'
        $expected = 'DUPLICATE_PORT,DUPLICATE_PORT,MATCHED'
    } else {
        $devices.Vector_A.Serial = ''
    }
    $failure = ''
    try { $null = Register-PhysicalChannel $modules $topology $loadErrors $result }
    catch { $failure = $_.Exception.Message }
    if ($failure -notlike '*No channels were opened*' -or ($result.Channels.Status -join ',') -ne $expected) {
        throw "Unexpected preflight outcome for $case. $failure"
    }
    foreach ($probe in $modules.Values) {
        if ($probe.Scans -ne 1 -or $probe.Opens) { throw "Unexpected scan or open count for $case." }
    }
    Write-Host "PASS preflight $case"
}
