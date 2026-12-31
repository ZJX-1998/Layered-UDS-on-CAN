<#
************************************************************************************************
* Function    : TestCanTopology.ps1
* Description : Verify the split hardware profiles, device references and routing errors.
* Parameters  : None
* Return      : None. Prints PASS for each validated case.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$appDir = Split-Path -Parent $PSScriptRoot
. (Join-Path $appDir 'scripts/DiagnosticRegistration.ps1')
$fixtureDir = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $fixtureDir -Force
$devicePath = Join-Path $fixtureDir 'physical_devices.json'
$channelPath = Join-Path $fixtureDir 'physical_channels.json'
$profiles = Join-Path $PSScriptRoot 'profiles'

try {
    # Read through the same loader used in production, including on Windows PowerShell 5.1.
    foreach ($caseName in 'shared', 'kvaser', 'deviceName', 'channelName', 'unknown', 'oldLabel', 'override', 'bitrate', 'serial', 'duplicatePort') {
        $deviceList = @(Import-UdsProfile $profiles 'physical_devices')
        $channelList = @(Import-UdsProfile $profiles 'physical_channels')
        $expected = ''
        switch ($caseName) {
            'shared' {
                $deviceList[1].Backend = 'vector'
                $deviceList += [pscustomobject]@{ Name='Missing'; Backend='Vector'; Serial='999' }
                $deviceList += [pscustomobject]@{ Name='Spare'; Backend='Peak'; Serial='' }
            }
            'kvaser' { $deviceList[0].Backend = 'kvaser' }
            'deviceName' { $deviceList[1].Name = 'vector_a'; $expected = 'Duplicate physical device name' }
            'channelName' { $channelList[2].Name = 'vector1'; $expected = 'Duplicate physical channel name' }
            'unknown' { $channelList[0].PhysicalDevice = 'Invalid'; $expected = 'unknown physical device' }
            'oldLabel' {
                $channelList[0] | Add-Member -NotePropertyName Device -NotePropertyValue 'Old label'
                $expected = 'Rename Device to DeviceLabel'
            }
            'override' {
                $channelList[0] | Add-Member -NotePropertyName Serial -NotePropertyValue '999'
                $expected = 'Move Backend and Serial'
            }
            'bitrate' { $channelList[1].Bitrate = 0; $expected = 'positive integer Bitrate' }
            'serial' { $deviceList[0].Serial = 100; $expected = "string field 'Serial'" }
            'duplicatePort' { $channelList[2].PhysicalDevice = 'Vector_A'; $expected = 'already belongs to physical channel' }
        }
        $deviceList | ConvertTo-Json | Set-Content -LiteralPath $devicePath -Encoding UTF8
        $channelList | ConvertTo-Json | Set-Content -LiteralPath $channelPath -Encoding UTF8
        $failure = ''
        try {
            $topology = Import-CanTopology $fixtureDir
            if ($caseName -eq 'kvaser' -and $topology.ChannelConfigsByName.Vector1.PhysicalDevice.Backend -cne 'Kvaser') {
                throw 'Kvaser backend was not normalized.'
            }
            if ($caseName -eq 'shared') {
                $channels = $topology.ChannelConfigsByName
                if ($channels.psbase.Count -ne 3 -or $channels.Vector2.PhysicalDevice.Serial -cne '101' -or
                    $channels.Vector2.PhysicalDevice.Backend -cne 'Vector') { throw 'Incorrect device mapping.' }
            }
        } catch { $failure = $_.Exception.Message }
        if ((!$expected -and $failure) -or ($expected -and $failure -notlike "*$expected*")) {
            throw "Case $caseName expected '$expected', received '$failure'."
        }
        Write-Host "PASS topology $caseName"
    }
} finally {
    Remove-Item -LiteralPath $fixtureDir -Recurse -Force
}
