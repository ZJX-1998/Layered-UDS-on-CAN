# [I] Motorola file path. [O] Validated S1/S2/S3 records merged at consecutive addresses.
function Read-SRecordFile([string]$Path) {
    return [LayeredUds.FirmwareImage]::Read((Resolve-Path -LiteralPath $Path -ErrorAction Stop).ProviderPath, $false)
}
