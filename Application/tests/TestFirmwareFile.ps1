# Read-only, standalone check. No vehicle, vendor DLL or other package file is required.
[CmdletBinding()]
param(
    [string]$Path,
    [ValidatePattern('^[0-9a-fA-F]{64}$')][string]$ExpectedImageSha256
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$app = Split-Path $PSScriptRoot -Parent
if ([string]::IsNullOrWhiteSpace($Path)) {
    $Path = Join-Path $app 'packages/BCM/fls_ram_drv.s19'
}
$resolved = (Resolve-Path -LiteralPath $Path -ErrorAction Stop).ProviderPath
$hash = (Get-FileHash -LiteralPath $resolved -Algorithm SHA256).Hash
Write-Host "[FILE] $resolved"
Write-Host ('[SIZE] {0} bytes' -f (Get-Item -LiteralPath $resolved).Length)
Write-Host "[SHA256] $hash"
Write-Host ('[HOST] PowerShell {0} | {1}-bit' -f $PSVersionTable.PSVersion,([IntPtr]::Size * 8))
. (Join-Path $app 'scripts/FileParser/FirmwareParser.ps1')
Write-Host ('[PARSER] {0}' -f [LayeredUds.FirmwareImage]::ParserRevision)
if ([IO.Path]::GetExtension($resolved) -in '.s19','.s28','.s37','.srec','.mot') {
    $counts = @{}
    $lineNo = 0
    foreach ($line in [IO.File]::ReadLines($resolved)) {
        $lineNo++
        if ($line.Trim() -match '^[sS]([0-9])') {
            $tag = 'S' + $Matches[1]
            if (!$counts.ContainsKey($tag)) { $counts[$tag] = 0 }
            $counts[$tag]++
            if ($tag -in 'S7','S8','S9') { Write-Host "[END] line $lineNo $tag" }
        }
    }
    $summary = foreach ($tag in ($counts.Keys | Sort-Object)) { "$tag=$($counts[$tag])" }
    Write-Host ('[RECORDS] ' + ($summary -join ' '))
}
try {
    $image = Read-FirmwareImage -Path $resolved
    $null = Test-FirmwareImage $image
    # Hash the normalized memory map, independent of line breaks, record sizes and entry point.
    # Each segment contributes its big-endian uint32 address and length followed by the payload.
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        foreach ($segment in $image.Segments) {
            foreach ($value in @($segment.Address,$segment.Length)) {
                $bytes = [BitConverter]::GetBytes([uint32]$value)
                if ([BitConverter]::IsLittleEndian) { [Array]::Reverse($bytes) }
                $null = $sha.TransformBlock($bytes,0,4,$bytes,0)
            }
            $null = $sha.TransformBlock($segment.Data,0,$segment.Length,$segment.Data,0)
        }
        $null = $sha.TransformFinalBlock([byte[]]@(),0,0)
        $imageHash = [BitConverter]::ToString($sha.Hash).Replace('-','')
    } finally { $sha.Dispose() }
    Write-Host "[IMAGE SHA256] $imageHash"
    foreach ($segment in $image.Segments) {
        Write-Host ('[PLAN] 0x{0:X8}..0x{1:X8} bytes={2}' -f $segment.Address,([long]$segment.Address+$segment.Length-1),$segment.Length)
    }
    if ($ExpectedImageSha256 -and $imageHash -ne $ExpectedImageSha256) {
        throw 'Image differs from the reference. Check the file, address ranges and payload before Run.'
    }
    if ($ExpectedImageSha256) { Write-Host '[MATCH] Image addresses, lengths and data match the reference.' }
    Write-Host ('[PASS] {0} segments={1} bytes={2}' -f $image.FileFormat,$image.SegmentCount,$image.TotalSize)
} catch {
    throw $_.Exception.GetBaseException().Message
}
