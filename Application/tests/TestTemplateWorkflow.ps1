# Exercise the workflow dispatcher and VIN validation with local PDU fixtures.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$app = Split-Path $PSScriptRoot -Parent
. (Join-Path $app 'scripts/WorkflowManager.ps1')
. (Join-Path $app 'scripts/UdsDiagnostics.ps1')
$info = Import-DiagnosticWorkflow (Join-Path $app 'workflows') 'Template'
if ($info.Definition.MinimumPduCapacity -ne 20) { throw 'Unexpected VIN response size.' }

function New-ReplyFixture([byte[]]$Bytes) {
    $client = [pscustomobject]@{ Bytes = $Bytes; Count = 0 }
    $client | Add-Member ScriptMethod SubmitRequest {
        param($Pdu, $Echo, $Timeout)
        if ([BitConverter]::ToString($Pdu) -ne '22-F1-90' -or $Echo -ne 2 -or $Timeout -ne 0) {
            throw 'Unexpected request.'
        }
        $this.Count++
        return $this.Count
    }
    $client | Add-Member ScriptMethod WaitForResult {
        return [pscustomobject]@{
            Success = $true
            Bytes = $this.Bytes
            Message = 'OK'
            Info = [pscustomobject]@{ Status=0; Nrc=0; Pending=0; TransportStatus=0; ElapsedUs=1 }
        }
    }
    return $client
}

$vin = 'ABC12345678901234'
$valid = [byte[]](@(0x62,0xF1,0x90) + [Text.Encoding]::ASCII.GetBytes($vin))
foreach ($case in 'single','pair','short','header','character') {
    $first = $valid.Clone()
    $names = @('BCM','TBOX')
    $expected = ''
    switch ($case) {
        'single'    { $names = @('BCM') }
        'short'     { $first = $valid[0..18]; $expected = 'expected 62 F1 90' }
        'header'    { $first[2] = 0; $expected = 'expected 62 F1 90' }
        'character' { $first[3] = 0x49; $expected = 'invalid VIN characters' }
    }
    $clients = @{ BCM = (New-ReplyFixture $first); TBOX = (New-ReplyFixture $valid) }
    $journal = [System.Collections.Generic.List[object]]::new()
    $messages = [System.Collections.Generic.List[string]]::new()
    $failure = ''
    try {
        Invoke-DiagnosticWorkflow $info $clients $names $journal 6>&1 |
            ForEach-Object { $messages.Add([string]$_) }
    } catch { $failure = $_.Exception.Message }
    if ((!$expected -and $failure) -or ($expected -and !$failure.Contains($expected))) {
        throw "Unexpected result in $case. $failure"
    }
    if ($journal.Count -ne $names.Count -or $clients.BCM.Count -ne 1 -or $clients.TBOX.Count -ne ($names.Count - 1)) {
        throw "Incorrect target count in $case."
    }
    $last = $names[-1]
    if (!($messages -join ' ').Contains("ECU=$last VIN=$vin")) { throw "Missing VIN for $last in $case." }
    Write-Host "PASS template $case"
}
