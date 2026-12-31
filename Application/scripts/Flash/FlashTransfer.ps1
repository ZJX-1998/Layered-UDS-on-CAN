# [I] Address and length are four-byte unsigned fields. [O] ALFID 44 + big-endian start and size.
function New-FlashAddressRecord([uint32]$Address, [uint32]$Length) {
    if (!$Length -or ([long]$Address + $Length - 1) -gt [uint32]::MaxValue) { throw 'Invalid flash range.' }
    $start = [BitConverter]::GetBytes($Address)
    $size = [BitConverter]::GetBytes($Length)
    if ([BitConverter]::IsLittleEndian) { [Array]::Reverse($start); [Array]::Reverse($size) }
    return ,([byte[]](@(0x44) + $start + $size))
}

# [I] Image contains normalized segments. No implicit sector rounding, gap filling or range expansion.
function Get-FlashErasePlan($Image) {
    $null = Test-FirmwareImage $Image
    foreach ($s in $Image.Segments) {
        [pscustomobject]@{ Address=$s.Address; Length=$s.Length }
    }
}

# [I] One segment. [O] Maximum record bytes, excluding SID and block counter.
function Invoke-RequestDownload($Context,$Segment) {
    $range = New-FlashAddressRecord $Segment.Address $Segment.Length
    $reply = Invoke-UdsExchange $Context ([byte[]](@(0x34,0x00) + $range)) 0
    if ($reply.Length -lt 3 -or ($reply[1] -band 15)) { throw 'Malformed 74 length format.' }
    $width = $reply[1] -shr 4
    if (!$width -or $reply.Length -ne (2 + $width)) { throw 'Invalid maxNumberOfBlockLength field.' }
    # Clamp before multiplication to avoid overflow on long ECU size fields.
    $limit = [Math]::Min([int]$Context.Capacity,4095)
    $maximum = 0
    for ($i=2; $i -lt $reply.Length; $i++) {
        $maximum = [Math]::Min($limit,[int]($maximum * 256 + $reply[$i]))
    }
    if ($maximum -le 2) { throw 'ECU block length cannot carry data.' }
    return ($maximum - 2)
}

# [I/O] Own one unfinished console line. Only a segment boundary or failure commits it.
# [I] TraceLine is a complete host message, separate from the diagnostic report.
function Write-FlashProgress($Progress, [switch]$Start, [switch]$End, [switch]$Failed, [string]$TraceLine) {
    if ($Start) {
        $Progress.LastText = ''
        if (!$Progress.ContainsKey('Inline')) {
            try { $Progress.Inline = ![Console]::IsOutputRedirected }
            catch { $Progress.Inline = $false }
        }
    }
    $finish = $End -or $Failed
    $elapsed = $Progress.Clock.ElapsedMilliseconds
    if (!$TraceLine -and !$Start -and !$finish -and $elapsed -lt $Progress.NextUpdate) { return }
    # A redirected file cannot erase a line. Keep the trace and one final summary per segment.
    if (!$Progress.Inline) {
        if ($TraceLine) { Write-Host $TraceLine }
        if (!$finish) { return }
    }
    $width = 99
    if ($Progress.Inline) {
        try {
            $columns = [Console]::WindowWidth
            if ($columns -gt 1) { $width = $columns - 1 }
        } catch { $width = 60 }
    }
    $previous = [Math]::Min($width,$Progress.LastText.Length)
    if ($TraceLine) {
        # Erase only the bar. Let the terminal wrap long PDUs and restore the bar below them.
        Write-Host ("`r" + (' ' * $previous) + "`r") -NoNewline
        Write-Host $TraceLine
        Write-Host $Progress.LastText.Substring(0,$previous) -ForegroundColor Green -NoNewline
        return
    }
    $Progress.NextUpdate = $elapsed + 200
    $seconds = $Progress.Clock.Elapsed.TotalSeconds
    $rate = $Progress.Sent / [Math]::Max(0.001,$seconds)
    $ratio = [double]$Progress.Sent / $Progress.Total
    $percent = [Math]::Floor(1000.0 * $ratio) / 10.0
    $time = 'ETA --'
    if ($Progress.Sent -eq $Progress.Total) { $time = 'Time {0:F1}s' -f $seconds }
    elseif ($rate -gt 0) { $time = 'ETA {0}s' -f [Math]::Ceiling(($Progress.Total-$Progress.Sent)/$rate) }

    $label = '{0:F1}%' -f $percent
    $details = ' | {0}/{1} bytes | {2:F1} KiB/s | {3}' -f $Progress.Sent,$Progress.Total,($rate/1024),$time
    if ($label.Length + $details.Length + 11 -gt $width) { $details = ' | ' + $time }
    if ($label.Length + $details.Length + 11 -gt $width) { $details = '' }
    # Reserve space for growing byte counters so the bar stays stable during most updates.
    $barWidth = [Math]::Min(40,[Math]::Max(8,$width - 46 - 2 * $Progress.Total.ToString().Length))
    $size = [Math]::Min($barWidth,$width - $label.Length - $details.Length - 3)
    $line = $label + $details
    if ($size -ge 4) {
        $done = [int][Math]::Floor($size * $ratio)
        $line = '[' + ('#' * $done) + ('-' * ($size-$done)) + '] ' + $line
    }
    $line = $line.Substring(0,[Math]::Min($width,$line.Length))
    $color = if ($Failed) { 'Red' } else { 'Green' }

    if ($Progress.Inline) {
        # A carriage return never moves up into an earlier TX/RX line. Pad away a longer ETA.
        $line = $line.PadRight($previous)
        $Progress.LastText = $line
        $line = "`r" + $line
    }
    Write-Host $line -ForegroundColor $color -NoNewline:(!$finish)
}

# [I] Transfer a complete segment. Advance counters only after the matching 76 response.
function Invoke-TransferData($Context,$Segment,[int]$BlockSize,$Progress) {
    if ($BlockSize -lt 1 -or $BlockSize -gt 4093) { throw 'Invalid transfer block size.' }
    # Plain list journals from standalone callers use the same quiet default.
    $display = $Context.Journal.PSObject.Properties['ShowTransferData']
    $traceOnErrorOnly = $null -eq $display -or !$display.Value
    # Start directly below the validated 74 response, before any 36 request.
    Write-FlashProgress $Progress -Start
    $counter = 1
    $offset = 0
    try {
        while ($offset -lt $Segment.Length) {
            $count = [Math]::Min($BlockSize,($Segment.Length - $offset))
            $request = [byte[]]::new($count + 2)
            $request[0] = 0x36
            $request[1] = $counter
            [Array]::Copy($Segment.Data,$offset,$request,2,$count)
            # Forward host records immediately, including the deferred TX/RX of a failed block.
            # The exchange already validates the response bytes and updates the shared journal.
            Invoke-UdsExchange $Context $request 1 -TraceOnErrorOnly:$traceOnErrorOnly 6>&1 |
                ForEach-Object {
                    if ($_ -is [System.Management.Automation.InformationRecord]) {
                        Write-FlashProgress $Progress -TraceLine ([string]$_)
                    }
                }
            $offset += $count
            $counter = ($counter + 1) -band 255
            $Progress.Sent += $count
            Write-FlashProgress $Progress -End:($offset -eq $Segment.Length)
        }
    } catch {
        Write-FlashProgress $Progress -Failed
        throw ('Transfer failed at 0x{0:X8}, BSC=0x{1:X2}. {2}' -f
            ([long]$Segment.Address + $offset),$counter,$_.Exception.Message)
    }
}

# [I] End only a fully acknowledged data transfer. Do not issue 37 on an ambiguous failure.
function Invoke-RequestTransferExit($Context) {
    $null = Invoke-UdsExchange $Context ([byte[]]@(0x37)) 0
}

# [I] Each contiguous region owns one download transaction with its own block counter.
function Invoke-FlashDownload($Context,$Image) {
    $null = Test-FirmwareImage $Image
    $progressState = @{
        Total=$Image.TotalSize; Sent=0L
        Clock=[Diagnostics.Stopwatch]::StartNew(); NextUpdate=0L
    }
    foreach ($segment in $Image.Segments) {
        Write-Host ('[DOWNLOAD] {0} segment={1} address=0x{2:X8} bytes={3}' -f
            $Image.FileName,($segment.Index+1),$segment.Address,$segment.Length)
        $block = Invoke-RequestDownload $Context $segment
        Invoke-TransferData $Context $segment $block $progressState
        Invoke-RequestTransferExit $Context
    }
    Write-Host ("[DOWNLOAD] {0} 100% ({1} bytes)" -f $Image.FileName,$progressState.Sent)
}

# [I] Windows are explicit inclusive hexadecimal bounds, with no sign extension above 0x7FFFFFFF.
function ConvertTo-FlashWindows($Windows) {
    foreach ($window in $Windows) {
        if ($window -isnot [string] -or $window -notmatch '^0x([0-9a-f]{1,8})-0x([0-9a-f]{1,8})$') {
            throw "Invalid address window '$window'. Use 0xSTART-0xEND."
        }
        $lo = [Convert]::ToUInt32($Matches[1],16)
        $hi = [Convert]::ToUInt32($Matches[2],16)
        if ($lo -gt $hi) { throw "Reversed address window '$window'." }
        [pscustomobject]@{ First=$lo; Last=$hi }
    }
}

# [I] Enforce any supplier-specific memory limits before submitting a diagnostic request.
function Assert-FlashLayout($Package,$Images) {
    $blocked = @(ConvertTo-FlashWindows $Package['ProtectedRanges'])
    $unit = $Package['EraseUnit']
    if ($null -eq $unit) { $unit = 0 }
    if (($unit -isnot [int] -and $unit -isnot [long]) -or $unit -lt 0 -or $unit -gt [uint32]::MaxValue) {
        throw 'EraseUnit must be a nonnegative integer byte count.'
    }
    foreach ($field in 'Driver','Application') {
        $allowed = @(ConvertTo-FlashWindows $Package[$field + 'Ranges'])
        foreach ($segment in $Images[$field].Segments) {
            $start = [long]$segment.Address
            $end = $start + $segment.Length - 1
            if ($allowed.Count -and !($allowed | Where-Object { $_.First -le $start -and $_.Last -ge $end })) {
                throw ('{0} segment at 0x{1:X8} exceeds the allowed ranges.' -f $field,$start)
            }
            if ($blocked | Where-Object { $_.First -le $end -and $_.Last -ge $start }) {
                throw ('{0} segment at 0x{1:X8} overlaps protected memory.' -f $field,$start)
            }
            if ($field -eq 'Application' -and $unit -and (($start % $unit) -or ($segment.Length % $unit))) {
                throw ('Unaligned erase range at 0x{0:X8}. Check the supplier sector map.' -f $start)
            }
        }
    }
    if (!$Package['ApplicationRanges'] -or !$Package['DriverRanges'] -or !$unit) {
        Write-Warning 'Incomplete supplier memory limits. Verify the displayed ranges and erase geometry before Run.'
    }
}

# [I] Package file names come from a literal workflow declaration. [O] One validated run selection.
# Validate reads PE headers and firmware bytes without executing workflow code or loading native DLLs.
function Import-FlashPackage([string]$Root,$Snapshot,$Definition) {
    $name = $Definition.RequiredEcus[0]
    if ($name -notmatch '^[a-zA-Z0-9_-]+$') { throw 'Invalid package directory name.' }
    $directory = Join-Path $Root $name
    $package = $Definition.FlashPackage
    $images = @{}
    $errors = [Collections.Generic.List[string]]::new()
    foreach ($field in 'Driver','Application','Algorithm') {
        $path = Join-Path $directory $package[$field]
        try {
            if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw 'Missing package file.' }
            if ($field -eq 'Algorithm') {
                [LayeredUds.SecurityAlgorithm]::Validate($path)
            } else {
                $image = Read-FirmwareImage $path
                $null = Test-FirmwareImage $image
                $images[$field] = $image
                foreach ($s in $image.Segments) {
                    Write-Host ('[PLAN] {0} 0x{1:X8}..0x{2:X8} bytes={3}' -f $field,$s.Address,([long]$s.Address+$s.Length-1),$s.Length)
                }
            }
        } catch { $errors.Add(('{0}: {1}' -f $path,$_.Exception.GetBaseException().Message)) }
    }
    if ($errors.Count) { throw ($errors -join ' | ') }
    if ($images.Driver.FilePath -eq $images.Application.FilePath) { throw 'Driver and APP must be distinct files.' }
    Assert-FlashLayout $package $images
    $ranges = @(Get-FlashErasePlan $images.Application)
    # Do not erase any part of the active RAM driver.
    foreach ($range in $ranges) {
        foreach ($ram in $images.Driver.Segments) {
            if ([long]$ram.Address -lt ([long]$range.Address + $range.Length) -and
                [long]$range.Address -lt ([long]$ram.Address + $ram.Length)) {
                throw 'The APP erase plan overlaps the RAM driver.'
            }
        }
    }
    return [pscustomobject]@{
        Driver=$images.Driver; Application=$images.Application; ErasePlan=$ranges
        AlgorithmPath=(Join-Path $directory $package.Algorithm); Algorithm=$null
        Capacity=$Snapshot.Clients[0].Parameters.Settings.Capacity
    }
}
