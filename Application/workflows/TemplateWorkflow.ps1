# Copy this file to <Name>Workflow.ps1 and rename Invoke-TemplateWorkflow to Invoke-<Name>Workflow.
# An empty array requests targets from -Ecu. For fixed targets, use e.g. @('BCM','TBOX').
# Set the minimum for the largest complete request or expected response, including its UDS header.
$WorkflowDefinition = @{
    RequiredEcus = @()
    MinimumPduCapacity = 20
}

<#
************************************************************************************************
* Function    : Invoke-TemplateWorkflow
* Description : Read DID F190 from all selected ECUs and print each 17-byte VIN. Replace the
*               request and decoder when creating a new workflow.
* Parameters  :
*   [I] Clients
*       Running ECU clients indexed by configured name.
*   [I] EcuNames
*       Validated targets in the requested order.
*   [I/O] Journal
*       Shared request and response records exported by the host.
* Return      : None. VIN strings are displayed on the console.
* Exceptions  : A failed request or invalid response fails the workflow after every reply is
*               inspected.
* Notes       : The ECU must support F190 in the current session. No session change or write is
*               requested.
************************************************************************************************
#>
function Invoke-TemplateWorkflow($Clients, [string[]]$EcuNames, $Journal) {
    # Supply the complete UDS PDU. ISO-TP handles segmentation and flow control.
    $request = [byte[]](0x22, 0xF1, 0x90)
    $results = Invoke-UdsBatch -Clients $Clients -EcuNames $EcuNames -RequestPdu $request -EchoByteCount 2 -Journal $Journal

    # Check each result separately so an unavailable ECU cannot hide another ECU's VIN.
    $failures = [System.Collections.Generic.List[string]]::new()
    foreach ($name in $EcuNames) {
        $reply = $results[$name]
        if ($reply.State -ne 'Positive') {
            $failures.Add("$name State=$($reply.State) NRC=$($reply.NRC) $($reply.Detail)")
            continue
        }
        $pdu = $reply.Response
        if ($null -eq $pdu -or $pdu.Length -ne 20 -or $pdu[0] -ne 0x62 -or
            $pdu[1] -ne 0xF1 -or $pdu[2] -ne 0x90) {
            $failures.Add("$name expected 62 F1 90 followed by exactly 17 VIN bytes.")
            continue
        }
        $vin = [Text.Encoding]::ASCII.GetString($pdu, 3, 17)
        if ($vin -cnotmatch '^[A-HJ-NPR-Z0-9]{17}$') {
            $failures.Add("$name returned invalid VIN characters.")
            continue
        }
        Write-Host "[VIN] ECU=$name VIN=$vin"
    }
    if ($failures.Count) { throw ($failures -join ' | ') }
}
