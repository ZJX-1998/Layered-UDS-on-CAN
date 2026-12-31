<#
************************************************************************************************
* Function    : TestConfigurationValidation.ps1
* Description : Exercise offline validation, alias suggestions and the startup guard across all
*               diagnostic modes.
* Parameters  : None
* Return      : None. Prints PASS when the checks complete.
* Exceptions  : Any unexpected acceptance, missing diagnostic or driver access fails the test.
* Notes       : Use isolated copies. Each diagnostic-mode test runs in a script-only directory
*               without a host or driver.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$app = Join-Path $root 'Application'
$scripts = Join-Path $app 'scripts'
$config = Join-Path $app 'config'
$entry = Join-Path $app 'UdsClient.ps1'
$profiles = Join-Path $PSScriptRoot 'profiles'
$source = Split-Path $PSScriptRoot -Parent
$null = New-Item -ItemType Directory -Path $scripts -Force
try {
    Copy-Item -LiteralPath $profiles -Destination $config -Recurse
    Copy-Item -LiteralPath (Join-Path $source 'UdsClient.ps1') -Destination $app
    Copy-Item -LiteralPath (Join-Path $source 'workflows') -Destination $app -Recurse
    foreach ($file in 'DiagnosticRegistration.ps1','ConfigurationValidation.ps1','WorkflowManager.ps1') {
        Copy-Item -LiteralPath (Join-Path $source "scripts/$file") -Destination $scripts
    }
    . (Join-Path $scripts 'DiagnosticRegistration.ps1')
    $lines = @(& $entry -Mode Validate 6>&1)
    if (($lines -join ' ') -notmatch 'PASS PhysicalDevices=3 PhysicalChannels=3 ECUs=4') {
        throw 'Standalone validation did not confirm the default routes.'
    }
    $devicePath = Join-Path $config 'physical_devices.json'
    $channelPath = Join-Path $config 'physical_channels.json'
    $ecuPath = Join-Path $config 'ecus.json'
    $devices = @(Import-UdsProfile $config 'physical_devices')
    $channels = @(Import-UdsProfile $config 'physical_channels')
    $profileData = Import-UdsProfile $config 'ecus'
    $channels[0].Name = 'BodayCAN'
    $channels[1].Name = 'PowerCAN'
    $channels[2].Name = 'ECAN'
    $channels | ConvertTo-Json | Set-Content -LiteralPath $channelPath -Encoding UTF8
    $profileData.Clients[0].PhysicalChannel = ' bodaycan '
    $profileData.Clients[1].PhysicalChannel = 'BodayCAN'
    $profileData.Clients[2].PhysicalChannel = 'PowerCAN'
    $profileData.Clients[3].PhysicalChannel = 'ECAN'
    # Two clients may share a functional endpoint. Physical request/response IDs remain exclusive.
    $profileData.Clients[0].Uds.KeepAlive = 2
    $profileData.Clients[1].Uds.KeepAlive = 2
    $profileData.Clients[1].Functional = '0x7DF'
    $profileData | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $ecuPath -Encoding UTF8
    $valid = Test-DiagnosticConfiguration $config
    Assert-DiagnosticConfiguration $valid -ShowRoutes
    if ($valid.Clients[0].Channel.Name -cne 'BodayCAN') { throw 'Alias normalization failed.' }

    # Independent mistakes in all files, including several in the same record.
    $devices[2].Serial = 102
    $devices[2].Backend = 'Unknown'
    $devices | ConvertTo-Json | Set-Content -LiteralPath $devicePath -Encoding UTF8
    $channels[2].PhysicalDevice = 'MissingDevice'
    $channels[2].Bitrate = -1
    $channels | ConvertTo-Json | Set-Content -LiteralPath $channelPath -Encoding UTF8
    $profileData.Clients[0].PhysicalChannel = 'Vector_A'
    $profileData.Clients[1].PhysicalChannel = 'InvalidChannel'
    $profileData.Clients[2].Rx = '0x20000000'
    $profileData.Clients[2].Tx = 'bad'
    $profileData.Clients[2].Uds.KeepAlive = 3
    $profileData.Clients[3].Name = 'tbox'
    $profileData.Defaults.Tp.STmin = 128
    $profileData | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $ecuPath -Encoding UTF8
    $expected = @("string field 'Serial'", 'unknown backend', 'MissingDevice', 'positive integer Bitrate',
        'Vector_A', 'Channels on this device: BodayCAN', 'InvalidChannel', '.Rx must', '.Tx must',
        '.Uds.KeepAlive', 'Duplicate ECU name', 'STmin', 'has no ECU')
    foreach ($mode in 'Validate','Run') {
        $messages = [System.Collections.Generic.List[string]]::new()
        $failure = ''
        try {
            & $entry -Mode $mode -Workflow Template -Ecu BCM,ICM -ConfigDir $config 6>&1 | ForEach-Object { $messages.Add([string]$_) }
        } catch { $failure = $_.Exception.Message }
        if ($failure -notlike 'Validation failed with *') { throw "Unexpected $mode result. $failure" }
        $output = $messages -join [Environment]::NewLine
        foreach ($token in $expected) {
            if (!$output.Contains($token)) { throw "Missing '$token' in $mode output. $output" }
        }
        if (!$output.Contains('Missing diagnostic target ICM')) {
            throw "Unexpected target requirements for $mode."
        }
        if (('DiagnosticHost' -as [type]) -or (Test-Path (Join-Path $app 'logs'))) {
            throw 'Preflight loaded the host or created a diagnostic log.'
        }
    }
    # Missing or unreadable documents must not hide errors in other readable files.
    Remove-Item -LiteralPath $devicePath
    '[{' | Set-Content -LiteralPath $channelPath -Encoding UTF8
    $errors = (Test-DiagnosticConfiguration $config).Issues -join ' '
    foreach ($token in 'physical_devices.json','physical_channels.json','STmin','Duplicate ECU name') {
        if (!$errors.Contains($token)) { throw "Missing independent check for $token." }
    }
    # The accepted snapshot still resolves the original configuration after disk edits.
    if ($valid.Clients[0].Channel.PhysicalDevice.Serial -cne '100' -or $valid.Issues.Count) {
        throw 'The previous snapshot was changed.'
    }
    Copy-Item -Path (Join-Path $profiles '*.json') -Destination $config -Force
    $data = Import-UdsProfile $config 'ecus'
    $data.Clients[1].Rx = $data.Clients[0].Tx
    $data | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $ecuPath -Encoding UTF8
    $errors = (Test-DiagnosticConfiguration $config).Issues -join ' '
    if (!$errors.Contains('conflicts with')) { throw 'Cross-client ID conflict was missed.' }
    Write-Host 'PASS offline validation, shared functional ID, multiple errors and startup guards'
} finally {
    Remove-Item -LiteralPath $root -Recurse -Force
}
