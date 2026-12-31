# UdsDiagnostics.ps1 | Convert validated settings and run diagnostic batches.
. (Join-Path $PSScriptRoot 'ConfigurationValidation.ps1')

<#
************************************************************************************************
* Function    : New-EcuConfig
* Description : Create a managed ECU configuration from validated values or an individual test
*               profile.
* Parameters  :
*   [I] EcuProfile
*       Parsed ecus.json when validating an individual client.
*   [I] EcuSpec
*       Client record for an individual conversion.
*   [I] Parameters
*       Optional validated snapshot values used by the entry script.
* Return      : A DiagnosticHost.EcuConfig ready for PhysicalChannel.AddEcuClient.
* Exceptions  : Invalid profile fields or a conversion error stop the operation.
* Notes       : Clone both sections so conversion never removes fields from the cached
*               snapshot.
************************************************************************************************
#>
function New-EcuConfig($EcuProfile, $EcuSpec, $Parameters) {
    if ($null -eq $Parameters) {
        $issues = [System.Collections.Generic.List[string]]::new()
        $defaults = Get-ProfileDefaults $EcuProfile $issues
        $Parameters = Resolve-EcuParameters $defaults $EcuSpec "ECU '$($EcuSpec.Name)'" $issues
        if ($issues.Count) { throw ($issues -join [Environment]::NewLine) }
    }
    $ecuConfig = [DiagnosticHost+EcuConfig]::new()
    foreach ($field in 'Tx','Rx','Functional') { $ecuConfig.$field = $Parameters.Ids[$field] }
    $ecuConfig.Capacity = $Parameters.Settings.Capacity
    if ($Parameters.PSObject.Properties['FunctionalRequests']) {
        $ecuConfig.FunctionalRequests = $Parameters.FunctionalRequests
    }
    $udsSettings = $Parameters.Settings.Uds.Clone()
    $tpSettings = $Parameters.Settings.Tp.Clone()
    # Policy and flow control fields live outside the native timing structures.
    $ecuConfig.KeepAlive = $udsSettings.KeepAlive
    $udsSettings.Remove('KeepAlive')
    $ecuConfig.Uds = [DiagnosticHost+Timing]$udsSettings
    foreach ($key in 'BS', 'STmin', 'WftMax', 'Padding') {
        $ecuConfig.$key = $tpSettings[$key]
        $tpSettings.Remove($key)
    }
    $ecuConfig.Tp = [DiagnosticHost+TpTiming]$tpSettings
    return $ecuConfig
}

# Keep the same list interface for workflows that annotate the current batch's results.
# Console-only runs release earlier batches before submitting the next request.
# Attach per-run output options to the journal without changing workflow signatures.
function New-DiagnosticJournal([switch]$LatestBatchOnly, [switch]$ShowTransferData) {
    $journal = [System.Collections.Generic.List[object]]::new()
    if ($LatestBatchOnly) {
        Add-Member -InputObject $journal -NotePropertyName LatestBatchOnly -NotePropertyValue $true
    }
    Add-Member -InputObject $journal -NotePropertyName ShowTransferData -NotePropertyValue ([bool]$ShowTransferData)
    return ,$journal
}

<#
************************************************************************************************
* Function    : Invoke-UdsBatch
* Description : Submit one UDS PDU to each target, then collect the accepted requests.
*               Independent clients can progress concurrently.
* Parameters  :
*   [I] Clients
*       Dictionary of running EcuClient objects indexed by ECU name.
*   [I] EcuNames
*       Unique target ECU names in submission order.
*   [I] RequestPdu
*       Complete UDS request including the SID, without ISO-TP headers.
*   [I] EchoByteCount
*       Bytes after the positive response SID that must match the request. Use 1 for 10 03 and
*       2 for a single-DID read or write.
*   [I/O] Journal
*       Shared list updated with a record for each target, even if submission fails.
*   [I] AddressingType / SuppressPositiveResponse / TimeoutMs
*       Select TX route and silence policy independently. A zero timeout inherits the ECU profile.
* Return      : OrderedDictionary keyed by ECU. State is Positive, Suppressed, Rejected, NotSubmitted or
*               Unconfirmed.
* Exceptions  : Per-client exceptions are stored in Detail so other results can still be
*               collected.
* Notes       : The UDS worker handles NRC 0x78. Pending is the number of matching
*               response-pending messages.
************************************************************************************************
#>
function Invoke-UdsBatch {
    param(
        $Clients,
        [string[]]$EcuNames,
        [byte[]]$RequestPdu,
        [uint32]$EchoByteCount,
        $Journal,
        [ValidateSet('Physical','Functional')][string]$AddressingType = 'Physical',
        [switch]$SuppressPositiveResponse,
        [uint32]$TimeoutMs = 0
    )
    $functional = $AddressingType -eq 'Functional'
    if ($functional -and ($EcuNames.Count -ne 1 -or $RequestPdu.Length -gt 7)) {
        throw 'Use one response owner and one classical CAN single frame per functional request.'
    }
    if ($SuppressPositiveResponse -and ($RequestPdu.Length -lt 2 -or !($RequestPdu[1] -band 0x80))) {
        throw 'The request must already contain a suppressed subfunction.'
    }
    # Clear once per batch, never between targets in the same batch.
    $latestOnly = $Journal.PSObject.Properties['LatestBatchOnly']
    if ($null -ne $latestOnly -and $latestOnly.Value) { $Journal.Clear() }
    $submittedEcuNames = @()
    $resultsByEcu = [ordered]@{}
    # Submit all requests first. $submittedEcuNames holds client names. Each row's Pending field counts matching 0x78 responses.
    foreach ($ecuName in $EcuNames) {
        $transactionResult = [pscustomobject][ordered]@{
            Name = $ecuName
            Addressing = $AddressingType
            SuppressPositiveResponse = [bool]$SuppressPositiveResponse
            Sid = '{0:X2}' -f $RequestPdu[0]
            State = 'NotSubmitted'
            Transaction = 0
            Status = $null
            NRC = $null
            Pending = 0
            Transport = $null
            ElapsedUs = 0
            Detail = ''
            Response = [byte[]]@()
        }
        # Both collections reference the same row so later state and response updates appear in the final report.
        $resultsByEcu[$ecuName] = $transactionResult
        $Journal.Add($transactionResult)
        try {
            # Zero in SubmitRequest's third argument selects the client's RequestTimeout. A transaction ID confirms submission only.
            Write-Host ('[UDS] Submit ECU={0} SID=0x{1} Bytes={2}' -f $ecuName, $transactionResult.Sid, $RequestPdu.Length)
            if ($functional -or $SuppressPositiveResponse) {
                $transactionResult.Transaction = $Clients[$ecuName].SubmitRequestWithOptions(
                    $RequestPdu, $EchoByteCount, $TimeoutMs, $functional, [bool]$SuppressPositiveResponse)
            } else {
                $transactionResult.Transaction = $Clients[$ecuName].SubmitRequest($RequestPdu, $EchoByteCount, $TimeoutMs)
            }
            $transactionResult.State = 'Unconfirmed'
            $submittedEcuNames += $ecuName
        } catch {
            $transactionResult.Detail = $_.Exception.GetBaseException().Message
        }
    }
    # Collect only accepted transactions. Native workers can progress other ECU requests while WaitForResult waits on one client.
    foreach ($ecuName in $submittedEcuNames) {
        $transactionResult = $resultsByEcu[$ecuName]
        try {
            $udsReply = $Clients[$ecuName].WaitForResult()
            # Status is the UDS outcome, NRC is the ECU rejection code, Transport is the lower-layer result and ElapsedUs uses microseconds.
            $transactionResult.Status = $udsReply.Info.Status
            $transactionResult.NRC = '0x{0:X2}' -f $udsReply.Info.Nrc
            $transactionResult.Pending = $udsReply.Info.Pending
            $transactionResult.Transport = $udsReply.Info.TransportStatus
            $transactionResult.ElapsedUs = $udsReply.Info.ElapsedUs
            $transactionResult.Response = $udsReply.Bytes
            $transactionResult.Detail = $udsReply.Message
            # WriteDataByIdentifier must echo exactly the requested two-byte DID after the response SID.
            # Status 2 indicates a negative response. Other failures stay Unconfirmed. Inspect Detail and the status fields for the cause.
            if ($udsReply.Success) {
                $transactionResult.State = 'Positive'
                if ($RequestPdu[0] -eq 0x2E) {
                    if ($RequestPdu.Length -lt 3) {
                        $transactionResult.State = 'Unconfirmed'
                        $transactionResult.Detail = 'Missing DID in the write request.'
                    } elseif ($null -eq $udsReply.Bytes -or $udsReply.Bytes.Length -ne 3 -or
                        $udsReply.Bytes[0] -ne 0x6E -or $udsReply.Bytes[1] -ne $RequestPdu[1] -or
                        $udsReply.Bytes[2] -ne $RequestPdu[2]) {
                        $transactionResult.State = 'Unconfirmed'
                        $transactionResult.Detail = 'Expected exactly 6E {0:X2} {1:X2}.' -f $RequestPdu[1], $RequestPdu[2]
                    }
                }
            } elseif ($SuppressPositiveResponse -and $udsReply.Info.Status -eq 1) {
                $transactionResult.State = 'Suppressed'
            } elseif ($udsReply.Info.Status -eq 2) { $transactionResult.State = 'Rejected' }
        } catch {
            $transactionResult.Detail = $_.Exception.GetBaseException().Message
        }
    }
    # Print the complete batch so an individual failure cannot hide another ECU's result.
    foreach ($transactionResult in $resultsByEcu.Values) {
        Write-Host ('[UDS] {0,-5} SID=0x{1} {2} Transaction={3} Status={4} NRC={5} Pending={6} TP={7} ElapsedUs={8} {9}' -f
            $transactionResult.Name, $transactionResult.Sid, $transactionResult.State,
            $transactionResult.Transaction, $transactionResult.Status, $transactionResult.NRC,
            $transactionResult.Pending, $transactionResult.Transport, $transactionResult.ElapsedUs,
            $transactionResult.Detail)
    }
    return $resultsByEcu
}

# [I] Context holds the active ECU, clients, stage and report. [O] Return one final PDU.
# A functional request selects one physical response owner. Silence is accepted only with SPRMIB.
# TraceOnErrorOnly defers console output until a failure. The journal always gets the complete PDU.
function Invoke-UdsExchange {
    param(
        $Context, [byte[]]$Request, [uint32]$EchoByteCount,
        [ValidateSet('Physical','Functional')][string]$AddressingType = 'Physical',
        [switch]$SuppressPositiveResponse,
        [switch]$AllowFinalNegative, [uint32]$TimeoutMs = 0,
        [switch]$TraceOnErrorOnly
    )
    $name = $Context.Name
    if ($AllowFinalNegative -and [BitConverter]::ToString($Request) -ne '31-01-F0-02') {
        throw 'The final negative exception applies only to the programming precheck.'
    }
    $requestHex = [BitConverter]::ToString($Request).Replace('-',' ')
    if (!$TraceOnErrorOnly) { Write-Host "[TX] $name $AddressingType $requestHex" }
    $options = @{
        Clients = $Context.Clients
        EcuNames = @($name)
        Journal = $Context.Journal
        RequestPdu = $Request
        EchoByteCount = $EchoByteCount
        AddressingType = $AddressingType
        SuppressPositiveResponse = $SuppressPositiveResponse
        TimeoutMs = $TimeoutMs
    }
    $responseHex = ''
    try {
        $rows = Invoke-UdsBatch @options 6>$null
        $row = $rows[$name]
        $pdu = $row.Response
        # Use the same full PDU text in the console and report. Retain the original response bytes.
        if ($null -ne $pdu -and $pdu.Length) {
            $responseHex = [BitConverter]::ToString($pdu).Replace('-',' ')
            if (!$TraceOnErrorOnly) { Write-Host "[RX] $name $responseHex" }
        }
        $row | Add-Member -NotePropertyMembers @{
            Stage = $Context.Stage
            RequestHex = $requestHex
            RequestLength = $Request.Length
            ResponseHex = $responseHex
        }
        if ($row.State -eq 'Suppressed' -and $SuppressPositiveResponse) { return ,([byte[]]@()) }
        if ($row.State -eq 'Rejected' -and $AllowFinalNegative -and $pdu.Length -eq 3 -and
            $pdu[0] -eq 0x7F -and $pdu[1] -eq 0x31 -and $pdu[2] -ne 0x78) {
            Write-Warning "F002 precheck rejected with $($row.NRC). Continuing per BCM policy."
            return ,$pdu
        }
        if ($row.State -ne 'Positive') {
            throw ("Stage {0} {1} {2}: {3} Status={4} NRC={5} TP={6} {7}" -f
                $Context.Stage,$name,$row.RequestHex,$row.State,$row.Status,$row.NRC,$row.Transport,$row.Detail)
        }
        if ($null -eq $pdu -or $pdu.Length -le $EchoByteCount -or $pdu[0] -ne ($Request[0]+0x40)) {
            throw "Invalid positive response to $($row.RequestHex)."
        }
        for ($i=1; $i -le $EchoByteCount; $i++) {
            $expected = $Request[$i]
            if ($SuppressPositiveResponse -and $i -eq 1) { $expected = $expected -band 0x7F }
            if ($pdu[$i] -ne $expected) { throw "Invalid echo at byte $i for $($row.RequestHex)." }
        }
        return ,$pdu
    } catch {
        # Replay only a failed deferred exchange. A timeout has no response to print.
        if ($TraceOnErrorOnly) {
            Write-Host "[TX] $name $AddressingType $requestHex"
            if ($responseHex) { Write-Host "[RX] $name $responseHex" }
        }
        throw
    }
}
