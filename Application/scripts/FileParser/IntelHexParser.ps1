# [I] Intel HEX file path. [O] Absolute byte addresses including segment or linear base records.
function Read-IntelHexFile([string]$Path) {
    return [LayeredUds.FirmwareImage]::Read((Resolve-Path -LiteralPath $Path -ErrorAction Stop).ProviderPath, $true)
}
