# BCM-specific supplier procedure. Only file names and literal metadata are read during Validate.
$WorkflowDefinition = @{
    RequiredEcus = @('BCM')
    MinimumPduCapacity = 4095
    FunctionalRequests = $true
    FlashPackage = @{
        Driver = 'flashdriver.s19'
        Application = 'application.s19'
        Algorithm = 'BCM1.dll'
        # Optional supplier constraints. Address windows use inclusive byte addresses.
        DriverRanges = @()
        ApplicationRanges = @()
        ProtectedRanges = @()
        EraseUnit = 0
    }
}

# [I] Context and full UDS PDU with SPRMIB set. Only the BCM physical response is collected.
function Invoke-BcmBroadcast($Context,[byte[]]$Request) {
    $response = Invoke-UdsExchange $Context $Request 1 -AddressingType Functional -SuppressPositiveResponse
    if ($Request[0] -eq 0x10 -and $response.Length -eq 0) {
        # Silence is not proof of success. Use the requested session only for TesterPresent scheduling.
        $Context.Clients[$Context.Name].SetSession([uint32]($Request[1] -band 0x7F))
    }
}

# [I] Require a matching routine ID and the specified single zero status byte.
function Invoke-BcmRoutine($Context,[byte[]]$Request,[switch]$Precheck) {
    $response = Invoke-UdsExchange $Context $Request 3 -AllowFinalNegative:$Precheck
    if ($Precheck -and $response[0] -eq 0x7F) { return }
    if ($response.Length -ne 5 -or $response[4] -ne 0) {
        throw ('Routine failed: {0}' -f [BitConverter]::ToString($response))
    }
}

# [I] Read F191 or F189. [O] Display text only. The exchange checks the positive SID and DID.
function Read-BcmVersion($Context,[byte]$Low) {
    $response = Invoke-UdsExchange $Context ([byte[]](0x22,0xF1,$Low)) 2
    $value = '<no data>'
    if ($response.Length -gt 3) {
        # Decode one byte per character so high bytes are never silently replaced with '?'.
        $text = [Text.Encoding]::GetEncoding(28591).GetString($response,3,($response.Length-3))
        $text = $text.TrimEnd([char[]]@(0,32))
        if ($text -cmatch '\A[ -~]+\z') {
            $value = $text
        } else {
            $value = [BitConverter]::ToString($response,3).Replace('-',' ')
        }
    }
    $Context.Journal[$Context.Journal.Count-1] | Add-Member -NotePropertyName Version -NotePropertyValue $value
    return $value
}

# [I] Both downloaded images use the same parameter-free integrity and dependency routines.
function Test-BcmDownloadedImage($Context) {
    Invoke-BcmRoutine $Context ([byte[]](0x31,0x01,0xF0,0x01))
    Invoke-BcmRoutine $Context ([byte[]](0x31,0x01,0xFF,0x01))
}

# [I] Clients and target list selected by the host. [I/O] Journal retains redacted transaction results.
# The host owns WorkflowResources and releases the supplier DLL after execution.
function Invoke-BcmFlashWorkflow($Clients,[string[]]$EcuNames,$Journal) {
    if ($EcuNames.Count -ne 1 -or $EcuNames[0] -ne 'BCM' -or $null -eq $WorkflowResources.Algorithm) {
        throw 'Expected one BCM client and a validated BCM package.'
    }
    $ctx = @{
        Name=$EcuNames[0]; Clients=$Clients; Journal=$Journal; Stage=1
        Capacity=$WorkflowResources.Capacity; Algorithm=$WorkflowResources.Algorithm
    }
    $client = $Clients[$ctx.Name]
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $eraseStarted = $false
    $resetConfirmed = $false
    $communicationOff = $false
    $dtcOff = $false
    try {
        Write-Host '[1/5] Pre-programming'
        Invoke-BcmBroadcast $ctx (0x10,0x83)
        Invoke-BcmRoutine $ctx (0x31,0x01,0xF0,0x02) -Precheck
        Invoke-BcmBroadcast $ctx (0x85,0x82)
        $dtcOff = $true
        Invoke-BcmBroadcast $ctx (0x28,0x83,0x01)
        $communicationOff = $true
        $hardware = Read-BcmVersion $ctx 0x91
        $before = Read-BcmVersion $ctx 0x89
        Write-Host "[HARDWARE] $hardware"
        Write-Host "[SOFTWARE BEFORE] $before"

        $ctx.Stage = 2
        Write-Host '[2/5] Programming preparation'
        $null = Invoke-UdsExchange $ctx (0x10,0x02) 1
        Invoke-SecurityAccess $ctx 3
        # Fixed supplier fingerprint record for this workflow.
        $fingerprint = [byte[]](0x2E,0xF1,0x84,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x00,0x01,0x02,0x03,0x04)
        $null = Invoke-UdsExchange $ctx $fingerprint 2

        $ctx.Stage = 3
        Write-Host '[3/5] Flash driver download'
        Invoke-FlashDownload $ctx $WorkflowResources.Driver
        Test-BcmDownloadedImage $ctx

        $ctx.Stage = 4
        Write-Host '[4/5] Application programming'
        foreach ($range in $WorkflowResources.ErasePlan) {
            $record = New-FlashAddressRecord $range.Address $range.Length
            $eraseStarted = $true
            Invoke-BcmRoutine $ctx ([byte[]](@(0x31,0x01,0xFF,0x00) + $record))
        }
        Invoke-FlashDownload $ctx $WorkflowResources.Application
        Test-BcmDownloadedImage $ctx
        $client.SetKeepAlive(0)
        $null = Invoke-UdsExchange $ctx (0x11,0x01) 1
        $resetConfirmed = $true
        Start-Sleep -Milliseconds 1000
        Invoke-BcmBroadcast $ctx (0x10,0x83)
        $client.SetKeepAlive(2)

        $ctx.Stage = 5
        Write-Host '[5/5] Post-programming'
        Invoke-BcmBroadcast $ctx (0x28,0x80,0x01)
        $communicationOff = $false
        Invoke-BcmBroadcast $ctx (0x85,0x81)
        $dtcOff = $false
        Invoke-BcmBroadcast $ctx (0x10,0x81)
        $client.SetKeepAlive(0)
        $null = Invoke-UdsExchange $ctx (0x14,0xFF,0xFF,0xFF) 0
        $after = Read-BcmVersion $ctx 0x89
        Write-Host "[SOFTWARE AFTER] $after"
        Write-Host ('[COMPLETE] BCM {0} -> {1} | {2:N1} s' -f $before,$after,$timer.Elapsed.TotalSeconds)
        Write-Host ('******************************************************************************************************')
        Write-Host ('                                                        *          *                                  ')
        Write-Host ('                                                        *        *                                    ')
        Write-Host ('                                  * * * * * * * *       *      *                                      ')
        Write-Host ('                                  *             *       *    *                                        ')
        Write-Host ('                                  *             *       *  *                                          ')
        Write-Host ('                                  *             *       ***                                           ')
        Write-Host ('                                  *             *       *   *                                         ')
        Write-Host ('                                  *             *       *     *                                       ')          
        Write-Host ('                                  * * * * * * * *       *       *                                     ')
        Write-Host ('                                                        *         *                                   ')
        Write-Host ('                                                        *           *                                 ')
        Write-Host ('******************************************************************************************************')
    } catch {
        $reason = $_.Exception.Message
        # Do not reset, clear DTCs or restart a partly erased application after a failure.
        if ($eraseStarted -and !$resetConfirmed) {
            throw "BCM stage $($ctx.Stage): $reason Erase started. No automatic reset. Check the bootloader and restore communication using the approved recovery procedure."
        }
        # Best effort only. A timed-out client remains quarantined by the UDS worker.
        if ($communicationOff -or $dtcOff) {
            try {
                Invoke-BcmBroadcast $ctx (0x10,0x83)
                if ($communicationOff) { Invoke-BcmBroadcast $ctx (0x28,0x80,0x01) }
                if ($dtcOff) { Invoke-BcmBroadcast $ctx (0x85,0x81) }
                Invoke-BcmBroadcast $ctx (0x10,0x81)
            } catch { $reason += ' Recovery: ' + $_.Exception.Message }
        }
        throw "BCM stage $($ctx.Stage): $reason Verify communication and DTC settings."
    }
}
