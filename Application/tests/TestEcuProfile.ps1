<#
************************************************************************************************
* Function    : TestEcuProfile.ps1
* Description : Verify per-ECU settings and reject malformed overrides without opening any devices.
* Parameters  : None
* Return      : None. Prints PASS after all configuration checks.
* Exceptions  : The effective configuration or an expected validation failure differs.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$appDir = Split-Path -Parent $PSScriptRoot
Add-Type -Path (Join-Path $appDir 'DiagnosticHost.cs')
. (Join-Path $appDir 'scripts/UdsDiagnostics.ps1')
. (Join-Path $appDir 'scripts/DiagnosticRegistration.ps1')
$profileText = Get-Content (Join-Path $PSScriptRoot 'profiles/ecus.json') -Raw -Encoding UTF8
$ecuProfile = $profileText | ConvertFrom-Json
foreach ($ecu in $ecuProfile.Clients) {
    $config = New-EcuConfig $ecuProfile $ecu
    if ($ecu.Uds.KeepAlive -ne 0 -or $config.KeepAlive -ne 0 -or $config.Capacity -ne 65536 -or
        $config.Uds.S3Client -ne 200 -or $config.BS -ne 8 -or $config.Tp.NCr -ne 1000) {
        throw "Unexpected default settings for $($ecu.Name)."
    }
}

# An explicit zero must override a nonzero default, even on a shared physical channel.
$ecuProfile.Defaults.Uds.KeepAlive = 2
$ecuProfile.Defaults.Tp.Padding = 170
$ecuProfile.Defaults.Tp.WftMax = 3
$bcmSpec = $ecuProfile.Clients[0]
$absSpec = $ecuProfile.Clients[1]
$absSpec.Uds = '{"KeepAlive":0,"RequestTimeout":10000,"S3Client":300}' | ConvertFrom-Json
$absSpec.Tp = '{"BS":0,"NCr":1500,"STmin":10,"Padding":0,"WftMax":0}' | ConvertFrom-Json
$absSpec | Add-Member -NotePropertyName PduCapacity -NotePropertyValue 8192
$absConfig = New-EcuConfig $ecuProfile $absSpec
if ($absConfig.KeepAlive -ne 0 -or $absConfig.Uds.RequestTimeout -ne 10000 -or
    $absConfig.Uds.S3Client -ne 300 -or $absConfig.BS -ne 0 -or $absConfig.Tp.NCr -ne 1500 -or
    $absConfig.STmin -ne 10 -or $absConfig.Padding -ne 0 -or $absConfig.WftMax -ne 0 -or
    $absConfig.Capacity -ne 8192) { throw 'Failed to apply client overrides.' }

$bcmSpec.PSObject.Properties.Remove('Uds')
$bcmSpec.PSObject.Properties.Remove('Tp')
$bcmConfig = New-EcuConfig $ecuProfile $bcmSpec
if ($bcmConfig.KeepAlive -ne 2 -or $bcmConfig.Uds.RequestTimeout -ne 60000 -or
    $bcmConfig.Tp.NCr -ne 1000 -or $bcmConfig.BS -ne 8 -or $bcmConfig.Padding -ne 170 -or
    $bcmConfig.WftMax -ne 3 -or $bcmConfig.Capacity -ne 65536) { throw 'Defaults leaked across clients.' }
$ecuProfile.Defaults.Uds.PSObject.Properties.Remove('KeepAlive')
if ((New-EcuConfig $ecuProfile $bcmSpec).KeepAlive -ne 0) { throw 'The fallback must be disabled.' }

foreach ($case in @(
    @{ Json = '{"Uds":{"KeepAlive":3}}'; Field = 'KeepAlive' }
    @{ Json = '{"Uds":{"KeepAlive":true}}'; Field = 'KeepAlive' }
    @{ Json = '{"Uds":{"KeepAlive":null}}'; Field = 'KeepAlive' }
    @{ Json = '{"Uds":{"KeepAlive":1,"S3Client":0}}'; Field = 'S3Client' }
    @{ Json = '{"Uds":{"S3Client":5000}}'; Field = 'S3Client' }
    @{ Json = '{"Uds":{"RequestTimeout":0}}'; Field = 'RequestTimeout' }
    @{ Json = '{"Tp":{"Padding":256}}'; Field = 'Padding' }
    @{ Json = '{"Tp":{"BadTimer":42}}'; Field = 'BadTimer' }
    @{ Json = '{"Tp":{"NCr":65536}}'; Field = 'NCr' }
    @{ Json = '{"Flow":{"BS":3}}'; Field = 'Flow' }
    @{ Json = '{"PduCapacity":1}'; Field = 'PduCapacity' }
)) {
    $invalidProfile = $profileText | ConvertFrom-Json
    $spec = $invalidProfile.Clients[0]
    $overrides = $case.Json | ConvertFrom-Json
    foreach ($setting in $overrides.PSObject.Properties) {
        $spec | Add-Member -Force -NotePropertyName $setting.Name -NotePropertyValue $setting.Value
    }
    $failure = ''
    try { $null = New-EcuConfig $invalidProfile $spec } catch { $failure = $_.Exception.Message }
    if ($failure -notlike "*$($case.Field)*") { throw "Unexpected result for $($case.Json). $failure" }
}
# Reject outdated or invalid ECU references before an ECU client can be registered.
$fixtureDir = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $fixtureDir
try {
    Copy-Item -Path (Join-Path $PSScriptRoot 'profiles/physical_*.json') -Destination $fixtureDir
    foreach ($case in 'legacy', 'unknown', 'missing') {
        $invalidProfile = $profileText | ConvertFrom-Json
        $spec = $invalidProfile.Clients[0]
        switch ($case) {
            'legacy' {
                $spec | Add-Member -NotePropertyName Bus -NotePropertyValue $spec.PhysicalChannel
                $spec.PSObject.Properties.Remove('PhysicalChannel')
                $expected = 'Rename it to PhysicalChannel'
            }
            'unknown' { $spec.PhysicalChannel = 'Unknown'; $expected = 'unknown physical channel' }
            'missing' {
                $spec.PSObject.Properties.Remove('PhysicalChannel')
                $expected = "requires a string field 'PhysicalChannel'"
            }
        }
        $invalidProfile | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $fixtureDir 'ecus.json') -Encoding UTF8
        $failure = (Test-DiagnosticConfiguration $fixtureDir).Issues -join ' '
        if ($failure -notlike "*$expected*") { throw "Invalid channel case $case failed. $failure" }
    }
} finally {
    Remove-Item -LiteralPath $fixtureDir -Recurse -Force
}
Write-Host 'PASS defaults, policy, zero overrides, isolation, capacity and validation'
