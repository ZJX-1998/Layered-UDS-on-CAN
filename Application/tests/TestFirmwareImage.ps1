# Offline parser tests. All files are temporary text records.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path $PSScriptRoot -Parent) 'scripts/FileParser/FirmwareParser.ps1')
$temp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $temp
try {
    $cases = @{
        'a.s19' = @('S1051010090AC7','S10510000102E7','S10510020304E1','S5030003F9','S9030000FC')
        'b.s28' = @('S206001010090AC6','S2060010000102E6','S2060010020304E0','S804000000FB')
        'c.s37' = @('S30700001010090AC5','S307000010000102E5','S307000010020304DF','S70500000000FA')
        'd.hex' = @(':02101000090ACB',':021000000102EB',':021002000304E5',':00000001FF')
    }
    foreach ($name in $cases.Keys) {
        $path = Join-Path $temp $name
        [IO.File]::WriteAllLines($path,[string[]]$cases[$name])
        $image = Read-FirmwareImage $path
        if ($image.UsesS9Compatibility -or !(Test-FirmwareImage $image) -or $image.TotalSize -ne 6 -or $image.SegmentCount -ne 2 -or
            $image.StartAddress -ne 0x1000 -or $image.EndAddress -ne 0x1011 -or
            [BitConverter]::ToString($image.Segments[0].Data) -ne '01-02-03-04' -or
            [BitConverter]::ToString($image.Segments[1].Data) -ne '09-0A') { throw "Unexpected normalized $name" }
    }
    # An S3 image may use the .s19 extension and an all-ones S7 start address.
    # Cover LF and CRLF, a missing final newline, and a zero-payload S0 header.
    $path = Join-Path $temp 'driver.s19'
    foreach ($separator in @("`n","`r`n")) {
        $records = 'S0030000FC','S307000010000102E5','S307000010020304DF','S705FFFFFFFFFE'
        [IO.File]::WriteAllText($path,($records -join $separator),[Text.Encoding]::ASCII)
        $image = Read-FirmwareImage $path
        if ($image.StartAddress -ne 0x1000 -or $image.EndAddress -ne 0x1003 -or $image.TotalSize -ne 4 -or
            $image.SegmentCount -ne 1 -or [BitConverter]::ToString($image.Segments[0].Data) -ne '01-02-03-04') {
            throw 'S7 entry address changed the download data.'
        }
    }
    # The entry address in an S9 marker never contributes bytes or changes a 32-bit load address.
    foreach ($last in 'S9030000FC','S903FFFFFE','s9031234b6') {
        [IO.File]::WriteAllLines($path,[string[]]@('S0030000FC','S3092000000001020304CC',$last))
        $warnings = @()
        $image = & { Read-FirmwareImage $path } 3>&1
        $warnings = @($image | Where-Object { $_ -is [System.Management.Automation.WarningRecord] })
        $parsed = @($image | Where-Object { $_ -is [LayeredUds.FirmwareImage] })
        if ($warnings.Count -ne 1 -or $warnings[0].Message -notlike '*S3*S9*' -or
            $parsed.Count -ne 1 -or !$parsed[0].UsesS9Compatibility -or
            $parsed[0].StartAddress -ne 0x20000000 -or $parsed[0].EndAddress -ne 0x20000003 -or
            $parsed[0].TotalSize -ne 4 -or [BitConverter]::ToString($parsed[0].Segments[0].Data) -ne '01-02-03-04') {
            throw "Unexpected S3/S9 result for $last"
        }
    }
    # Exercise the exact exception unwrapping used by Import-FlashPackage.
    foreach ($test in @(
        @{Last='S804000000FB'; Expected='expected=S7, actual=S8'}
        @{Last='S9030000FD'; Expected='Checksum mismatch'}
        @{Last='S904000000FB'; Expected='extra bytes=1'}
        @{Last='S9040000FB'; Expected='S-Record count mismatch'}
        @{Last='S706FFFFFFFF00FD'; Expected='extra bytes=1'}
        @{Last='S705FFFFFFFFFF'; Expected='Checksum mismatch'}
    )) {
        [IO.File]::WriteAllLines($path,[string[]]@('S307000010000102E5',$test.Last))
        $message = ''
        try { $null = Read-FirmwareImage $path } catch { $message = $_.Exception.GetBaseException().Message }
        if (!$message.Contains('line 2:') -or !$message.Contains($test.Expected)) { throw "Missing diagnostic: $message" }
    }
    $path = Join-Path $temp 'extended.ihex'
    [IO.File]::WriteAllLines($path,[string[]]@(':020000021000EC',':021000000102EB',':020000040002F8',':021002000304E5',':00000001FF'))
    $image = Read-FirmwareImage $path
    if ($image.StartAddress -ne 0x11000 -or $image.EndAddress -ne 0x21003) { throw 'Wrong HEX base.' }
    foreach ($bad in @(
        @{File='a.s19'; Data=@('S307000010000102E5')}
        @{File='a.s19'; Data=@('S307000010000102E5','S9030000FC','S9030000FC')}
        @{File='a.s19'; Data=@('S307000010000102E5','S9030000FC','S307000010020304DF')}
        @{File='a.s19'; Data=@('S307000010000102E5','S5030002FA','S9030000FC')}
        @{File='a.s19'; Data=@('S307000010000102E5','S10510020304E1','S9030000FC')}
        @{File='a.s19'; Data=@('S206001010090AC6','S9030000FC')}
        @{File='a.s19'; Data=@('S9030000FC')}
        @{File='a.s19'; Data=@('S10510000102E8','S9030000FC')}
        @{File='a.s19'; Data=@('S10510000102E7','S104100100EA','S9030000FC')}
        @{File='a.s19'; Data=@('S10510000102E7','S5030003F9','S9030000FC')}
        @{File='d.hex'; Data=@(':021000000102EB')}
        @{File='d.hex'; Data=@(':021000000102EB',':00000001FF',':00000001FF')}
        @{File='d.hex'; Data=@(':02100000010200',':00000001FF')}
        @{File='d.hex'; Data=@(':02FFFF000102FD',':00000001FF')}
    )) {
        $path = Join-Path $temp $bad.File
        [IO.File]::WriteAllLines($path,[string[]]$bad.Data)
        $failed = $false
        try { $null = Read-FirmwareImage $path } catch { $failed = $true }
        if (!$failed) { throw "Parser accepted invalid input: $($bad.Data)" }
    }
    Write-Host 'PASS firmware normalization, base addresses, checksums, overlap, count, termination, S3/S9 compatibility and page crossing'
} finally { Remove-Item -LiteralPath $temp -Recurse -Force }
