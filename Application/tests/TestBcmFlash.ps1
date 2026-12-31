# Exercise the production workflow, parser, UDS batch and report using in-memory clients only.
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$app = Split-Path $PSScriptRoot -Parent
foreach ($script in 'WorkflowManager','UdsDiagnostics','DiagnosticRegistration','Security/SecurityAccess',
    'FileParser/FirmwareParser','Flash/FlashTransfer') {
    . (Join-Path $app "scripts/$script.ps1")
}
$info = Import-DiagnosticWorkflow (Join-Path $app 'workflows') 'BcmFlash'
$snapshot = Select-WorkflowConfiguration (Test-DiagnosticConfiguration (Join-Path $PSScriptRoot 'profiles')) $info @()
if ($snapshot.Issues.Count -or $snapshot.TargetNames.Count -ne 1 -or $snapshot.TargetNames[0] -ne 'BCM' -or
    $snapshot.Clients[0].Parameters.Settings.Uds.KeepAlive -ne 2) { throw 'Invalid flash target or policy.' }

# [I] Use the same validated workflow metadata as Import-FlashPackage for all fixture paths.
# Both record formats describe the same RAM driver and two noncontiguous application segments.
function New-TestPackage([string]$Root,$Definition) {
    $dir = Join-Path $Root $Definition.RequiredEcus[0]
    $package = $Definition.FlashPackage
    $null = New-Item -ItemType Directory -Path $dir
    $driver = if ([IO.Path]::GetExtension($package.Driver) -in '.hex','.ihex') {
        ':020000042000DA',':0400000001020304F2',':00000001FF'
    } else {
        'S3092000000001020304CC','S70500000000FA'
    }
    $application = if ([IO.Path]::GetExtension($package.Application) -in '.hex','.ihex') {
        ':02101000090ACB',':021000000102EB',':021002000304E5',':00000001FF'
    } else {
        'S1051010090AC7','S10510000102E7','S10510020304E1','S9030000FC'
    }
    [IO.File]::WriteAllLines((Join-Path $dir $package.Driver),[string[]]$driver)
    [IO.File]::WriteAllLines((Join-Path $dir $package.Application),[string[]]$application)

    # The PE fixture holds header bytes only. No file is loaded as executable code.
    $b = [byte[]]::new(1024)
    foreach ($pair in @(@(0,0x5A4D),@(60,128),@(128,0x4550),@(132,0x1014C),@(148,0x200000E0),
            @(152,0x10B),@(244,16),@(248,4096),@(388,4096),@(392,512),@(396,512),@(536,1),@(544,4160),@(576,4192))) {
        [BitConverter]::GetBytes([int]$pair[1]).CopyTo($b,$pair[0])
    }
    [Text.Encoding]::ASCII.GetBytes('GenerateKeyEx').CopyTo($b,608)
    [IO.File]::WriteAllBytes((Join-Path $dir $package.Algorithm),$b)
}

# [I] Scenario sets a deterministic terminal response. No physical CAN ports are created.
function New-TestBcm([string]$Scenario) {
    $c = [pscustomobject]@{
        Case=$Scenario; Sent=[Collections.Generic.List[string]]::new()
        Modes=[Collections.Generic.List[int]]::new(); Sessions=[Collections.Generic.List[int]]::new()
        Last=''; Silent=$false
    }
    $c | Add-Member ScriptMethod SetKeepAlive { param($Mode) $this.Modes.Add($Mode) }
    $c | Add-Member ScriptMethod SetSession { param($Session) $this.Sessions.Add($Session) }
    $c | Add-Member ScriptMethod SubmitRequestWithOptions {
        param($Bytes,$Echo,$Timeout,$Functional,$Silent)
        $this.Last = [BitConverter]::ToString($Bytes)
        if (!$Functional -or !$Silent -or $Echo -ne 1 -or $Timeout -ne 0 -or
            $this.Last -notin '10-83','85-82','28-83-01','28-80-01','85-81','10-81') { throw 'Invalid broadcast.' }
        $this.Silent = $true
        $this.Sent.Add($this.Last)
        return $this.Sent.Count
    }
    $c | Add-Member ScriptMethod SubmitRequest {
        param($Bytes,$Echo,$Timeout)
        $this.Last = [BitConverter]::ToString($Bytes)
        $this.Silent = $false
        $this.Sent.Add($this.Last)
        return $this.Sent.Count
    }
    $c | Add-Member ScriptMethod WaitForResult {
        $status = 0
        $nrc = 0
        $data = [byte[]]@()
        if ($this.Silent) { $status = 1 }
        else {
            $r = $this.Last
            switch -Wildcard ($r) {
                '31-01-F0-02' {
                    if ($this.Case -eq 'timeout') { $status=-7 }
                    elseif ($this.Case -eq 'precheck') { $data=0x7F,0x31,0x22; $status=2; $nrc=0x22 }
                    else { $data=0x71,1,0xF0,2,0 }
                    break
                }
                '22-F1-91' {
                    $data=0x62,0xF1,0x91,72,87
                    switch ($this.Case) {
                        'zeroVersion' { $data=0x62,0xF1,0x91,0,0,0,0 }
                        'rawVersion' { $data=0x62,0xF1,0x91,0xFF,0x80,1 }
                        'wrongDid' { $data=0x62,0xF1,0x89,0 }
                        'wrongSid' { $data=0x63,0xF1,0x91,0 }
                        'versionTimeout' { $status=-7; $data=@() }
                    }
                }
                '22-F1-89' {
                    $data=0x62,0xF1,0x89,83,87
                    switch ($this.Case) {
                        'zeroVersion' { $data=0x62,0xF1,0x89,0,0,0,0 }
                        'rawVersion' {
                            if ($this.Sent.Contains('11-01')) { $data=0x62,0xF1,0x89,0x20,0x20 }
                            else { $data=0x62,0xF1,0x89 }
                        }
                        'versionNrc' { $data=0x7F,0x22,0x31; $status=2; $nrc=0x31 }
                    }
                }
                '10-02' { $data=0x50,2,0,50,1,244 }
                '27-03' { $data=0x67,3,0xCE,0xAB }
                '27-04-55-AA' { $data=0x67,4 }
                '2E-F1-84-*' { $data=0x6E,0xF1,0x84 }
                '34-00-44-*' { $data=0x74,0x40,0,0,0,5; if ($this.Case -eq 'badsize') { $data=0x74,0x10,2 } }
                '36-*' {
                    $data=0x76,[Convert]::ToByte($r.Substring(3,2),16)
                    if ($this.Case -eq 'counter') { $data[1]=9 }
                    if ($this.Case -eq 'blockNrc') { $data=0x7F,0x36,0x73; $status=2; $nrc=0x73 }
                    if ($this.Case -eq 'blockTimeout') { $data=@(); $status=-7 }
                }
                '37' { $data=@(0x77) }
                '31-01-F0-01' { $data=0x71,1,0xF0,1,0 }
                '31-01-FF-01' { $data=0x71,1,0xFF,1,0 }
                '31-01-FF-00-44-*' { $data=0x71,1,0xFF,0,0; if ($this.Case -eq 'erase') { $data[4]=1 } }
                '11-01' { $data=0x51,1 }
                '14-FF-FF-FF' { $data=@(0x54) }
                default { throw "Unexpected request $r" }
            }
        }
        return [pscustomobject]@{ Success=($status -eq 0); Bytes=[byte[]]$data; Message='test'
            Info=[pscustomobject]@{Status=$status; Nrc=$nrc; Pending=0; TransportStatus=0; ElapsedUs=50} }
    }
    return $c
}
# Capture actual Write-Host records. Redirected output keeps just the final segment summary.
function Test-ProgressOrder($Messages) {
    $expectedStart = @('0.0','0.0','66.6')
    $expectedEnd = @('100.0','66.6','100.0')
    $started = $ended = 0
    for ($i=0; $i -lt $Messages.Count; $i++) {
        if ($Messages[$i] -match '^\[RX\] BCM 74 ') {
            $next = $Messages[$i+1].Replace(',','.')
            if (![Console]::IsOutputRedirected -and !$next.Contains($expectedStart[$started] + '%')) {
                throw "Missing progress after 74: $next"
            }
            $started++
        }
        if ($Messages[$i] -eq '[TX] BCM Physical 37') {
            $last = $Messages[$i-1].Replace(',','.')
            if (!$last.Contains($expectedEnd[$ended] + '%')) { throw "Missing progress before 37: $last" }
            $ended++
        }
    }
    if ($started -ne 3 -or $ended -ne 3) { throw 'Expected the driver and both APP segments.' }
}

$root = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
try {
    New-TestPackage $root $info.Definition
    $info.Resources = Import-FlashPackage $root $snapshot $info.Definition
    $images = @{Driver=$info.Resources.Driver; Application=$info.Resources.Application}
    $settings = @{DriverRanges=@('0x20000000-0x20000003'); ApplicationRanges=@('0x1000-0x1011'); EraseUnit=2}
    Assert-FlashLayout $settings $images
    foreach ($bad in @(@{ProtectedRanges=@('0x1002-0x1008')},@{EraseUnit=4},@{ApplicationRanges=@('0x1000-0x1003')})) {
        $failed = $false
        try { Assert-FlashLayout $bad $images } catch { $failed = $true }
        if (!$failed) { throw 'Missing memory layout rejection.' }
    }
    $provider = [pscustomobject]@{ }
    $provider | Add-Member ScriptMethod Generate {
        param($Seed,$Level,$Variant)
        if ($Level -ne 3 -or $Variant -cne 'BCM' -or [BitConverter]::ToString($Seed) -ne 'CE-AB') { throw 'Unexpected vendor arguments.' }
        return ,([byte[]](0x55,0xAA))
    }
    $info.Resources.Algorithm = $provider
    foreach ($scenario in 'positive','consoleOnly','verboseBlocks','verboseConsole','zeroVersion','rawVersion','wrongDid','wrongSid','versionTimeout','versionNrc','precheck','timeout','badsize','counter','erase') {
        $client = New-TestBcm $scenario
        $show = $scenario -in 'verboseBlocks','verboseConsole'
        $consoleOnly = $scenario -in 'consoleOnly','verboseConsole'
        $journal = New-DiagnosticJournal -LatestBatchOnly:$consoleOnly -ShowTransferData:$show
        $messages = [Collections.Generic.List[string]]::new()
        $errorMessage = ''
        try {
            Invoke-DiagnosticWorkflow $info @{BCM=$client} @('BCM') $journal 6>&1 |
                ForEach-Object { $messages.Add([string]$_) }
        }
        catch { $errorMessage = $_.Exception.Message }
        $sequence = $client.Sent -join '|'
        if ($scenario -in 'positive','consoleOnly','verboseBlocks','verboseConsole','precheck','zeroVersion','rawVersion') {
            if ($errorMessage) { throw "$errorMessage $sequence" }
            foreach ($line in @(
                '[TX] BCM Physical 27 03','[RX] BCM 67 03 CE AB',
                '[TX] BCM Physical 27 04 55 AA','[RX] BCM 67 04',
                '[TX] BCM Physical 37','[RX] BCM 77'
            )) {
                if (!$messages.Contains($line)) { throw "Missing console PDU: $line" }
            }
            $blockLines = @($messages | Where-Object { $_ -match '^\[TX\] BCM Physical 36 |^\[RX\] BCM 76 ' })
            $expectedBlocks = @(
                '[TX] BCM Physical 36 01 01 02 03','[RX] BCM 76 01',
                '[TX] BCM Physical 36 02 04','[RX] BCM 76 02',
                '[TX] BCM Physical 36 01 01 02 03','[RX] BCM 76 01',
                '[TX] BCM Physical 36 02 04','[RX] BCM 76 02',
                '[TX] BCM Physical 36 01 09 0A','[RX] BCM 76 01'
            )
            if (($show -and ($blockLines -join '|') -cne ($expectedBlocks -join '|')) -or
                (!$show -and $blockLines.Count)) {
                throw "Unexpected transfer output or progress for $scenario."
            }
            Test-ProgressOrder $messages
            if ($messages -match '^\[(SEED|KEY)\]') { throw 'Duplicate security log.' }
            if ($consoleOnly) {
                if ($journal.Count -ne 1 -or $journal[0].Version -ne 'SW' -or $sequence -ne $normalSequence) {
                    throw 'Console-only mode changed the workflow or retained previous batches.'
                }
                Write-Host "PASS BCM $scenario"
                continue
            }
            $versions = @($journal[4].Version,$journal[5].Version,$journal[$journal.Count-1].Version) -join '|'
            $expectedVersions = switch ($scenario) {
                'zeroVersion' { '00 00 00 00|00 00 00 00|00 00 00 00' }
                'rawVersion' { 'FF 80 01|<no data>|20 20' }
                default { 'HW|SW|SW' }
            }
            if ($versions -cne $expectedVersions) { throw "Unexpected version display: $versions" }
            $expected = @(
                '10-83','31-01-F0-02','85-82','28-83-01','22-F1-91','22-F1-89','10-02','27-03','27-04-55-AA',
                '2E-F1-84-01-02-03-04-05-06-07-08-09-00-01-02-03-04',
                '34-00-44-20-00-00-00-00-00-00-04','36-01-01-02-03','36-02-04','37','31-01-F0-01','31-01-FF-01',
                '31-01-FF-00-44-00-00-10-00-00-00-00-04','31-01-FF-00-44-00-00-10-10-00-00-00-02',
                '34-00-44-00-00-10-00-00-00-00-04','36-01-01-02-03','36-02-04','37',
                '34-00-44-00-00-10-10-00-00-00-02','36-01-09-0A','37','31-01-F0-01','31-01-FF-01',
                '11-01','10-83','28-80-01','85-81','10-81','14-FF-FF-FF','22-F1-89')
            if ($sequence -ne ($expected -join '|') -or ($client.Sessions -join ',') -ne '3,3,1' -or
                ($client.Modes -join ',') -ne '0,2,0') { throw "Bad order: $sequence" }
            if ($journal.Count -ne $expected.Length -or $journal[28].Stage -ne 4 -or $journal[29].Stage -ne 5) {
                throw 'Journal count or stage boundary failed.'
            }
            if ($scenario -in 'positive','verboseBlocks') {
                $normalSequence = $sequence
                $report = Join-Path $root 'mock.json'
                $routes = [Collections.Generic.List[object]]::new()
                Export-DiagnosticReport $report Run '' $routes $journal @{} BcmFlash @('BCM') 6>$null
                $rows = (Get-Content -LiteralPath $report -Raw | ConvertFrom-Json).Requests
                if ($rows.Count -ne $expected.Length) { throw 'Wrong report length.' }
                for ($i=0; $i -lt $rows.Count; $i++) {
                    if ($rows[$i].RequestHex -cne $expected[$i].Replace('-',' ') -or
                        $rows[$i].RequestLength -ne ($expected[$i] -split '-').Count -or
                        $rows[$i].ResponseHex -cne [BitConverter]::ToString([byte[]]$rows[$i].Response).Replace('-',' ')) {
                        throw "Report differs from transaction $i."
                    }
                }
                if ($rows[7].ResponseHex -ne '67 03 CE AB' -or $rows[8].ResponseHex -ne '67 04' -or
                    $rows[11].ResponseHex -ne '76 01' -or $rows[12].ResponseHex -ne '76 02') {
                    throw 'Incomplete security or transfer response.'
                }
            }
        } else {
            $expectedError = @{
                timeout='Status=-7'; badsize='block length'; counter='Invalid echo'; erase='Erase started'
                wrongDid='Invalid echo'; wrongSid='Invalid positive response'
                versionTimeout='Status=-7'; versionNrc='NRC=0x31'
            }
            if ($scenario -in 'wrongDid','wrongSid','versionTimeout','versionNrc' -and $client.Sent.Contains('10-02')) {
                throw "Programming started despite a failed version request: $scenario"
            }
            if (!$errorMessage.Contains($expectedError[$scenario]) -or $client.Sent.Contains('11-01') -or
                $sequence.Contains('34-00-44-00-00-10')) { throw "Unexpected $scenario failure: $errorMessage $sequence" }
        }
        Write-Host "PASS BCM $scenario"
    }
    # Verify deferred failures, including a timeout where no RX line should be fabricated.
    foreach ($case in 'counter','blockNrc','blockTimeout') {
        foreach ($show in $false,$true) {
            $client = New-TestBcm $case
            $journal = New-DiagnosticJournal -ShowTransferData:$show
            $ctx = @{Clients=@{BCM=$client}; Name='BCM'; Journal=$journal; Stage=4}
            $state = @{Inline=$true; Name='error'; Sent=0L; Total=2; NextUpdate=0L; Clock=[Diagnostics.Stopwatch]::StartNew()}
            $messages = [Collections.Generic.List[string]]::new()
            $errorMessage = ''
            try {
                Invoke-TransferData $ctx ([pscustomobject]@{Data=[byte[]](1,2); Length=2; Address=4096}) 2 $state 6>&1 |
                    ForEach-Object { $messages.Add([string]$_) }
            } catch { $errorMessage = $_.Exception.Message }
            $rx = @{counter='76 09'; blockNrc='7F 36 73'; blockTimeout=''}[$case]
            $expectedText = '[TX] BCM Physical 36 01 01 02'
            if ($rx) { $expectedText += "|[RX] BCM $rx" }
            $detail = @{counter='Invalid echo'; blockNrc='NRC=0x73'; blockTimeout='Status=-7'}[$case]
            $frames = @($messages | Where-Object { $_ -match '^\[(TX|RX)\]' })
            if (($frames -join '|') -cne $expectedText -or !$errorMessage.Contains($detail) -or
                $messages[0] -notmatch '0[.,]0%' -or $messages[-1] -notmatch '0[.,]0%' -or
                !$errorMessage.Contains('0x00001000, BSC=0x01') -or $state.Sent -ne 0 -or
                $journal[0].RequestHex -cne '36 01 01 02' -or $journal[0].ResponseHex -cne $rx) {
                throw "Unexpected transfer failure trace for $case (show=$show): $errorMessage $messages"
            }
        }
        Write-Host "PASS transfer error $case"
    }
    # A deterministic clock checks throttling and prevents rounding an incomplete image up to 100%.
    $clock = [pscustomobject]@{ElapsedMilliseconds=0L; Elapsed=[TimeSpan]::Zero}
    $sample = @{Inline=$true; Sent=0L; Total=10000L; NextUpdate=0L; Clock=$clock}
    $rendered = @(& {
        Write-FlashProgress $sample -Start
        $sample.Sent = 9999L
        $clock.ElapsedMilliseconds = 199L
        Write-FlashProgress $sample
        $clock.ElapsedMilliseconds = 200L
        $clock.Elapsed = [TimeSpan]::FromMilliseconds(200)
        Write-FlashProgress $sample
        $sample.Sent = 10000L
        Write-FlashProgress $sample -End
    } 6>&1)
    if ($rendered.Count -ne 3 -or [string]$rendered[1] -notmatch '99[.,]9%' -or
        [string]$rendered[2] -notmatch '100[.,]0%') { throw 'Unexpected refresh interval or percentage.' }
    for ($i=0; $i -lt $rendered.Count; $i++) {
        if (!$rendered[$i].MessageData.Message.StartsWith("`r") -or
            $rendered[$i].MessageData.NoNewLine -ne ($i -lt 2)) {
            throw 'Only the final refresh should commit a line.'
        }
    }
    Write-Host 'PASS carriage return, refresh interval and final line'

    # Replay carriage returns in memory to detect stale characters and accidental line breaks.
    foreach ($inline in $true,$false) {
        foreach ($show in $true,$false) {
            $ctx = @{Clients=@{BCM=(New-TestBcm 'positive')}; Name='BCM'; Stage=4
                Journal=(New-DiagnosticJournal -ShowTransferData:$show)}
            $state = @{Inline=$inline; Sent=0L; Total=4; NextUpdate=0L; Clock=$clock}
            $segment = [pscustomobject]@{Data=[byte[]](1,2,3,4); Length=4; Address=0}
            $records = @(Invoke-TransferData $ctx $segment 2 $state 6>&1)
            $rows = [Collections.Generic.List[string]]::new()
            $tail = ''
            $col = 0
            foreach ($record in $records) {
                $msg = $record.MessageData.Message
                if (!$inline -and ($record.MessageData.NoNewLine -or $msg.Contains("`r"))) {
                    throw 'Redirected progress used an interactive control.'
                }
                foreach ($ch in $msg.ToCharArray()) {
                    if ($ch -eq [char]13) { $col = 0; continue }
                    if ($col -lt $tail.Length) { $tail = $tail.Remove($col,1).Insert($col,[string]$ch) }
                    else { $tail += $ch }
                    $col++
                }
                if (!$record.MessageData.NoNewLine) {
                    $rows.Add($tail.TrimEnd())
                    $tail = ''
                    $col = 0
                }
            }
            $expectedRows = if ($show) { 5 } else { 1 }
            if ($rows.Count -ne $expectedRows -or $tail -or $rows[-1] -notmatch '100[.,]0%') {
                throw "Progress left an extra or unfinished line: $rows"
            }
            if ($show -and ($rows[0] -cne '[TX] BCM Physical 36 01 01 02' -or
                $rows[1] -cne '[RX] BCM 76 01' -or $rows[2] -cne '[TX] BCM Physical 36 02 03 04' -or
                $rows[3] -cne '[RX] BCM 76 02')) { throw "Transfer traces were overwritten: $rows" }
        }
    }
    Write-Host 'PASS last-line rendering and separated TX/RX'

    # Exercise block counter wrap at 255 and restart at 1 without a DLL or ECU.
    $client = New-TestBcm 'wrap'
    $ctx = @{Clients=@{BCM=$client}; Name='BCM'; Journal=[Collections.Generic.List[object]]::new(); Stage=4}
    $state = @{Name='wrap'; Sent=0L; Total=257; NextUpdate=0L; Clock=[Diagnostics.Stopwatch]::StartNew()}
    Invoke-TransferData $ctx ([pscustomobject]@{Data=[byte[]]::new(257); Length=257; Address=0}) 1 $state 6>$null
    if ($client.Sent[254] -ne '36-FF-00' -or $client.Sent[255] -ne '36-00-00' -or $client.Sent[256] -ne '36-01-00') { throw 'BSC wrap failed.' }
    Write-Host 'PASS FF -> 00 -> 01'

    # Check the largest supported TransferData PDU, including its final byte.
    $data = [byte[]]::new(4093)
    $data[4092] = 0xA5
    $state = @{Inline=$true; Name='full'; Sent=0L; Total=4093; NextUpdate=0L; Clock=[Diagnostics.Stopwatch]::StartNew()}
    $ctx.Journal = New-DiagnosticJournal -LatestBatchOnly -ShowTransferData
    $lines = @(Invoke-TransferData $ctx ([pscustomobject]@{Data=$data; Length=4093; Address=0}) 4093 $state 6>&1 |
        ForEach-Object { [string]$_ })
    $full = '36 01 ' + [BitConverter]::ToString($data).Replace('-',' ')
    if ($lines -cnotcontains "[TX] BCM Physical $full" -or $lines -cnotcontains '[RX] BCM 76 01' -or
        $ctx.Journal[0].RequestHex -cne $full -or $ctx.Journal[0].RequestLength -ne 4095) {
        throw 'Full TransferData PDU was truncated.'
    }
    Write-Host 'PASS full 4095-byte PDU'
} finally { if (Test-Path $root) { Remove-Item -LiteralPath $root -Recurse -Force } }
