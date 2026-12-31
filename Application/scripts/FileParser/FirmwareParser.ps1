# Compile the managed record reader once, without loading any native diagnostic module.
if (!('LayeredUds.FirmwareImage' -as [type])) {
    Add-Type -Path (Join-Path $PSScriptRoot 'FirmwareImage.cs') -ErrorAction Stop
}
# Windows PowerShell cannot replace a managed class in the current session.
$firmwareRevisionField = [LayeredUds.FirmwareImage].GetField('ParserRevision')
if ($null -eq $firmwareRevisionField -or $firmwareRevisionField.GetRawConstantValue() -ne 'SREC-3') {
    throw 'Stale firmware reader. Close this PowerShell process and open a new one, then retry Validate.'
}
. (Join-Path $PSScriptRoot 'SRecordParser.ps1')
. (Join-Path $PSScriptRoot 'IntelHexParser.ps1')

# [I] Path is a literal local firmware path. [O] Normalized address-sorted FirmwareImage.
function Read-FirmwareImage([string]$Path) {
    switch ([IO.Path]::GetExtension($Path).ToLowerInvariant()) {
        { $_ -in '.s19','.s28','.s37','.mot','.srec' } {
            $image = Read-SRecordFile -Path $Path
            if ($image.UsesS9Compatibility) {
                Write-Warning ("{0} uses S3 data with an S9 terminator. Ignoring the entry address. Verify the image against the intended package before Run." -f $image.FileName)
            }
            return $image
        }
        { $_ -in '.hex','.ihex' } { return Read-IntelHexFile -Path $Path }
        default { throw "Unsupported firmware format: $Path" }
    }
}

# [I] Image may come from either reader. Validate ranges before any destructive operation.
function Test-FirmwareImage($Image) {
    if ($null -eq $Image -or !$Image.SegmentCount) { throw 'Missing firmware segments.' }
    $end = -1L
    $total = 0L
    foreach ($segment in $Image.Segments) {
        if (!$segment.Length -or [long]$segment.Address -le $end) { throw 'Invalid or overlapping segment.' }
        $end = [long]$segment.Address + $segment.Length - 1
        if ($end -gt [uint32]::MaxValue) { throw 'Segment exceeds the 32-bit address space.' }
        $total += $segment.Length
    }
    if ($total -ne $Image.TotalSize -or $Image.StartAddress -ne $Image.Segments[0].Address -or
        $Image.EndAddress -ne $end) { throw 'Inconsistent firmware metadata.' }
    return $true
}
