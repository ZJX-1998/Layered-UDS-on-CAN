# Import the managed binding only. Validate does not run native DLL initialization code.
if (!('LayeredUds.SecurityAlgorithm' -as [type])) {
    Add-Type -Path (Join-Path $PSScriptRoot 'SecurityAlgorithm.cs') -ErrorAction Stop
}

# [I] Context carries one ECU client, the diagnostic journal and a loaded supplier adapter.
# [I] Level is the odd requestSeed subfunction. The key subfunction is the next even value.
function Invoke-SecurityAccess($Context, [ValidateRange(1,125)][int]$Level) {
    if (($Level -band 1) -eq 0) { throw 'SecurityAccess requires an odd seed level.' }
    $seed = $key = $send = $null
    try {
        $reply = Invoke-UdsExchange $Context ([byte[]](0x27,$Level)) 1
        if ($reply.Length -lt 3) { throw 'SecurityAccess returned no seed.' }
        $seed = [byte[]]$reply[2..($reply.Length - 1)]
        if (!($seed -ne 0)) {
            Write-Host '[SECURITY] ECU reports that the level is already unlocked.'
            return
        }
        $key = $Context.Algorithm.Generate($seed, [uint32]$Level, $Context.Name)
        if ($null -eq $key -or !$key.Length -or $key.Length -gt 32) { throw 'Invalid supplier key length.' }
        $send = [byte[]](@(0x27,($Level + 1)) + $key)
        $null = Invoke-UdsExchange $Context $send 1
    } finally {
        if ($null -ne $seed) { [Array]::Clear($seed,0,$seed.Length) }
        if ($null -ne $key) { [Array]::Clear($key,0,$key.Length) }
        if ($null -ne $send) { [Array]::Clear($send,0,$send.Length) }
    }
}
