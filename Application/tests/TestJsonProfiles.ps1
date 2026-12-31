<#
************************************************************************************************
* Function    : TestJsonProfiles.ps1
* Description : Check JSON array handling without loading a driver or a protocol library.
* Parameters  : None
* Return      : None. Prints PASS for each supported JSON output mode.
* Exceptions  : A record is lost, nested, misrouted or accepted with an invalid name.
* Notes       : Windows PowerShell runs its native parser. PowerShell 7 also tests the older
*               single-array output behavior via NoEnumerate. All files are private fixtures.
************************************************************************************************
#>
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../scripts/DiagnosticRegistration.ps1')
$profiles = Join-Path $PSScriptRoot 'profiles'
$tempDir = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $tempDir
try {
    # Keep the parser option local to this script. The 5.1 cmdlet has no NoEnumerate parameter.
    $PSDefaultParameterValues = @{}
    $modes = @('Default')
    if ((Get-Command ConvertFrom-Json).Parameters.ContainsKey('NoEnumerate')) {
        $modes += 'SingleArray'
    }
    foreach ($parserMode in $modes) {
        if ($parserMode -eq 'SingleArray') {
            $PSDefaultParameterValues['ConvertFrom-Json:NoEnumerate'] = $true
            $probe = @('[1,2]' | ConvertFrom-Json)
            if ($probe.Count -ne 1 -or $probe[0] -isnot [array]) { throw 'Parser mode was not applied.' }
        }
        $topology = Import-CanTopology $profiles
        $ecuProfile = Import-UdsProfile $profiles 'ecus'
        if ($topology.PhysicalDevicesByName.Count -ne 3 -or $topology.ChannelConfigsByName.Count -ne 3 -or
            $topology.ChannelConfigsByName['Vector2'].PhysicalDevice.Serial -cne '101' -or
            $ecuProfile.Clients.Count -ne 4) { throw 'Unexpected default profile structure.' }

        $devicesPath = Join-Path $tempDir 'physical_devices.json'
        $channelsPath = Join-Path $tempDir 'physical_channels.json'
        $oneDevice = '{"Name":"DeviceA","Backend":"Vector","Serial":"00123"}'
        "[$oneDevice]" | Set-Content -LiteralPath $devicesPath -Encoding UTF8
        '[{"Name":"Line1","PhysicalDevice":"DeviceA","ChannelLabel":"CAN 1","Bitrate":500000}]' |
            Set-Content -LiteralPath $channelsPath -Encoding UTF8
        $topology = Import-CanTopology $tempDir
        if ($topology.ChannelConfigsByName['Line1'].PhysicalDevice.Serial -cne '00123') {
            throw 'Single-record lookup or serial formatting failed.'
        }
        foreach ($invalid in '{}', '{"Name":123}') {
            "[$oneDevice,$invalid]" | Set-Content -LiteralPath $devicesPath -Encoding UTF8
            $failure = ''
            try { $null = Import-CanTopology $tempDir } catch { $failure = $_.Exception.Message }
            $expected = foreach ($key in 'Name','Backend','Serial') {
                "physical_devices.json (record 2) requires a string field '$key'."
            }
            if ($failure -ne ($expected -join [Environment]::NewLine)) {
                throw "Unexpected validation result. $failure"
            }
        }
        '[]' | Set-Content -LiteralPath $devicesPath -Encoding UTF8
        if (@(Import-UdsProfile $tempDir 'physical_devices').Count -ne 0) { throw 'Expected zero devices.' }
        Write-Host "PASS JSON profiles. PowerShell=$($PSVersionTable.PSVersion) Mode=$parserMode"
    }
} finally {
    Remove-Item -LiteralPath $tempDir -Recurse -Force
}
